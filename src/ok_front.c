/* OkCore front (ok/front.h): bounded blocking-handler HTTP/1.1 server with a
 * streaming relay to a loopback upstream. Self-contained: libc + pthreads.
 *
 * Threads and ownership
 *  - The thread in ok_front_run ("loop") owns the listener and every
 *    connection that is not being served: it accepts, reads request heads
 *    with non-blocking recv, enforces the idle/head deadlines, answers
 *    431/408/503 itself and lingers on closing sockets. Idle and slow
 *    connections therefore never hold a worker.
 *  - A connection with a complete head goes to the bounded ready queue;
 *    one of the `workers` threads takes it, parses the head, runs the
 *    blocking handler, finishes the response and hands the connection back
 *    (returned list + wake pipe) with a verdict: keep, close (linger) or
 *    abort. Exactly one thread touches a connection at any time.
 *  - Only the loop closes client sockets. A worker closes its upstream
 *    socket under f->mu, so the loop can shutdown(2) both sockets of a
 *    request to cancel it (stop after the drain time) without racing a
 *    recycled descriptor number.
 *  - ok_front_stop only writes one byte to a pipe (async-signal-safe).
 *
 * Sockets are non-blocking everywhere; workers wait in poll(2) with
 * deadlines, so every blocking step is bounded by a timeout.
 *
 * Framing is never copied between hops: the request head is parsed strictly
 * and rebuilt for the upstream, bodies are decoded and re-framed
 * (Content-Length or chunked) on each side.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* accept4, SOCK_CLOEXEC */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* SO_NOSIGPIPE, TCP_NODELAY, INADDR_LOOPBACK */
#endif
#if !defined(__linux__) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "ok/front.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#elif defined(SO_NOSIGPIPE)
#define SEND_FLAGS 0 /* SIGPIPE is suppressed per socket (sock_setup) */
#else
#error "ok_front needs MSG_NOSIGNAL or SO_NOSIGPIPE"
#endif

#define IO_BUF 65536          /* relay and file buffer of a worker */
#define LINGER_MS 1000        /* wait for the peer's FIN after a final response */
#define LINGER_MAX (16u << 20) /* bytes discarded while lingering */
#define DRAIN_MAX 65536       /* unread request body read off to keep a connection */
#define DRAIN_MS 2000         /* ... within this time */
#define TRAILER_MAX 8192      /* chunked trailer section */
#define ACCEPT_BURST 64
#define WORKER_STACK (1024 * 1024) /* handler threads */
#define UP_MAX_HEADERS 256    /* upstream response header lines */
#define MAX_TIMEOUT_MS 86400000u
#define MAX_TYPE 256          /* Content-Type value */
#define MAX_COOKIE_LINE 4096
#define MAX_READ (1u << 30)   /* one read call */
#define HEAD_BUF (OK_FRONT_MAX_UPSTREAM_HEAD + OK_FRONT_MAX_RES_HEADER_BYTES + 1024)

enum { C_IDLE, C_HEAD, C_QUEUED, C_LINGER };        /* conn.state (loop) */
enum { V_KEEP, V_CLOSE, V_ABORT };                  /* conn.verdict (worker) */
enum { B_NONE, B_LENGTH, B_CHUNKED };               /* request body framing */
enum { R_NONE, R_FIXED, R_CHUNKED, R_UNTIL_CLOSE }; /* response framing */
enum { U_NONE, U_LENGTH, U_CHUNKED, U_EOF };        /* upstream response framing */
enum { CH_SIZE, CH_SIZE_LF, CH_DATA, CH_DATA_CR, CH_DATA_LF, CH_TRAILER, CH_TRAILER_LF,
       CH_END_LF, CH_DONE };

typedef struct hdr {
    char *name;
    char *value;
} hdr;

typedef struct chunked {
    int state;
    unsigned digits;
    unsigned trailer; /* bytes of the trailer section so far */
    unsigned line;    /* bytes of the current trailer line */
    uint64_t left;
} chunked;

typedef struct conn {
    int fd;
    int state;
    int up_fd;       /* upstream socket of the request being served, or -1 (f->mu) */
    int active;      /* a worker has it (f->mu) */
    int verdict;
    unsigned served; /* requests answered on this connection */
    size_t slot;
    char peer[INET_ADDRSTRLEN];
    char *buf;       /* request head + read-ahead; capacity cfg.max_head */
    size_t len, scanned, head_len;
    size_t lingered;
    long long deadline;
    struct conn *next;
} conn;

typedef struct worker {
    ok_front *f;
    char *ibuf; /* chunked request read-ahead; capacity cfg.max_head */
    size_t ipos, ilen;
    char *io;    /* IO_BUF */
    char *hbuf;  /* response header lines added by the handler */
    char *head;  /* HEAD_BUF: response heads, upstream request heads */
    char *up;    /* upstream response head */
    char *tpath; /* request path without the query */
    hdr *uh;     /* upstream response headers */
    char date[96];
    time_t date_at;
} worker;

struct ok_front {
    ok_front_config cfg;
    int lfd;
    uint16_t port;
    int stop_pipe[2], wake_pipe[2];
    pthread_mutex_t mu;
    pthread_cond_t cv;
    conn *q_head, *q_tail; /* complete requests waiting for a worker (mu) */
    size_t q_len;
    unsigned busy;         /* workers serving a request (mu) */
    conn *ret_head;        /* handed back by workers (mu) */
    int quit;              /* workers exit (mu) */
    int stopping;          /* stop requested: responses close (mu) */
    int cancel;            /* drain time over: I/O is aborted (mu) */
    conn **conns;          /* loop only */
    size_t nconns;
    pthread_t *threads;
    worker *workers;
    unsigned nthreads;
    int ran, sig_installed;
    long long accept_pause;
    struct sigaction old_int, old_term;
};

struct ok_front_res {
    ok_front_req *req;
    int started;     /* a head was (or is being) sent */
    int done;        /* the response is complete on the wire */
    int failed;      /* sticky negative result of a failed response */
    int mode;
    int head_only;   /* HEAD request */
    int close;       /* "Connection: close" was announced */
    int force_close;
    int status;
    unsigned n_headers;
    size_t hlen;
};

struct ok_front_req {
    ok_front *f;
    conn *c;
    worker *w;
    ok_front_res *res;
    char *method, *target, *path;
    const char *query;
    unsigned minor, n_headers;
    int keepalive, has_cl, expect;
    int body_mode, body_done, body_err;
    int64_t length;
    uint64_t remaining, body_read, body_limit;
    chunked ch;
    size_t rpos;             /* next unread read-ahead byte in c->buf */
    long long read_deadline; /* absolute bound for body reads, 0: none */
    int fwd_sent;            /* a relay wrote to an upstream: never again */
    int client_data;         /* unread client bytes pending: stop polling for input */
    hdr headers[OK_FRONT_MAX_HEADERS];
};

typedef struct uphead {
    int status;
    const char *reason;
    unsigned n;
    int chunked, has_len;
    uint64_t length;
} uphead;

static volatile sig_atomic_t g_sig_fd = -1;
static ok_front *g_sig_front;

/* ---- small helpers -------------------------------------------------------- */

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The peer's FIN as a poll event, where the system has one: it is seen even
 * while unread bytes (a pipelined request) are still waiting in front of it. */
#ifdef POLLRDHUP
#define POLL_FIN POLLRDHUP
#else
#define POLL_FIN 0
#endif

static int lower(int ch) { return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch; }

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (lower((unsigned char)*a) != lower((unsigned char)*b)) return 0;
    return *a == *b;
}

/* a[0..n) equals the NUL-terminated b, ASCII case-insensitive. */
static int ieqn(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!b[i] || lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return 0;
    return b[n] == '\0';
}

/* pat: a header name, or a prefix when it ends in '*'. */
static int pat_match(const char *pat, const char *name)
{
    size_t n = strlen(pat), i;
    if (!n || pat[n - 1] != '*') return ieq(pat, name);
    for (i = 0; i + 1 < n; i++)
        if (!name[i] || lower((unsigned char)name[i]) != lower((unsigned char)pat[i])) return 0;
    return 1;
}

static int list_match(const char *const *list, const char *name)
{
    if (!list) return 0;
    for (; *list; list++)
        if (pat_match(*list, name)) return 1;
    return 0;
}

/* The same three for client request names on their way to the upstream, with
 * '_' read as '-': some upstreams treat the two alike, so "X_Forwarded_For"
 * must not get past a rule written for "X-Forwarded-For". */
static int fold(int ch) { return ch == '_' ? '-' : lower(ch); }

static int feq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (fold((unsigned char)*a) != fold((unsigned char)*b)) return 0;
    return *a == *b;
}

static int fpat_match(const char *pat, const char *name)
{
    size_t n = strlen(pat), i;
    if (!n || pat[n - 1] != '*') return feq(pat, name);
    for (i = 0; i + 1 < n; i++)
        if (!name[i] || fold((unsigned char)name[i]) != fold((unsigned char)pat[i])) return 0;
    return 1;
}

static int flist_match(const char *const *list, const char *name)
{
    if (!list) return 0;
    for (; *list; list++)
        if (fpat_match(*list, name)) return 1;
    return 0;
}

static int is_tchar(unsigned char ch)
{
    if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) return 1;
    switch (ch) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '*': case '+':
    case '-': case '.': case '^': case '_': case '`': case '|': case '~':
        return 1;
    default:
        return 0;
    }
}

static int token_ok(const char *s, size_t n)
{
    size_t i;
    if (!n) return 0;
    for (i = 0; i < n; i++)
        if (!is_tchar((unsigned char)s[i])) return 0;
    return 1;
}

/* Field value bytes: HTAB, SP, visible ASCII and (unless ascii_only) obs-text. */
static int value_ok(const char *s, size_t n, int ascii_only)
{
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\t' || (ch >= 0x20 && ch < 0x7F) || (ch >= 0x80 && !ascii_only)) continue;
        return 0;
    }
    return 1;
}

/* Visible ASCII only (no SP): request targets, Location. */
static int visible_ok(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if ((unsigned char)s[i] <= 0x20 || (unsigned char)s[i] >= 0x7F) return 0;
    return 1;
}

static int target_ok(const char *s, size_t n)
{
    return n && s[0] == '/' && visible_ok(s, n) && !memchr(s, '#', n);
}

static int host_ok(const char *s)
{
    size_t n = strlen(s), i;
    if (!n || n > 255) return 0;
    for (i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            ch == '.' || ch == '-' || ch == '_' || ch == ':' || ch == '[' || ch == ']')
            continue;
        return 0;
    }
    return 1;
}

/* Whether the comma-separated list `value` has `token` (case-insensitive). */
static int list_has_token(const char *value, const char *token)
{
    const char *p = value;
    while (*p) {
        const char *s, *e;
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        s = p;
        while (*p && *p != ',') p++;
        e = p;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
        if (e > s && ieqn(s, (size_t)(e - s), token)) return 1;
    }
    return 0;
}

/* Whether a Connection header among h[0..n) names `name` as hop-by-hop. */
static int nominated(const hdr *h, unsigned n, const char *name)
{
    unsigned i;
    for (i = 0; i < n; i++)
        if (ieq(h[i].name, "connection") && list_has_token(h[i].value, name)) return 1;
    return 0;
}

static const char *reason_of(int status)
{
    switch (status) {
    case 100: return "Continue";
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 203: return "Non-Authoritative Information";
    case 204: return "No Content";
    case 205: return "Reset Content";
    case 206: return "Partial Content";
    case 300: return "Multiple Choices";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 307: return "Temporary Redirect";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 402: return "Payment Required";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 406: return "Not Acceptable";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 410: return "Gone";
    case 411: return "Length Required";
    case 412: return "Precondition Failed";
    case 413: return "Content Too Large";
    case 414: return "URI Too Long";
    case 415: return "Unsupported Media Type";
    case 416: return "Range Not Satisfiable";
    case 417: return "Expectation Failed";
    case 421: return "Misdirected Request";
    case 422: return "Unprocessable Content";
    case 425: return "Too Early";
    case 426: return "Upgrade Required";
    case 428: return "Precondition Required";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 451: return "Unavailable For Legal Reasons";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    case 505: return "HTTP Version Not Supported";
    default: return NULL;
    }
}

/* IMF-fixdate, independent of the locale. */
static void http_date(char *out, size_t cap, time_t t)
{
    static const char wd[7][4] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char mo[12][4] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    struct tm tm;
    if (!gmtime_r(&t, &tm)) memset(&tm, 0, sizeof tm);
    snprintf(out, cap, "%.3s, %02u %.3s %04u %02u:%02u:%02u GMT", wd[(unsigned)tm.tm_wday % 7],
             (unsigned)tm.tm_mday % 100, mo[(unsigned)tm.tm_mon % 12],
             (unsigned)(tm.tm_year + 1900) % 10000, (unsigned)tm.tm_hour % 100,
             (unsigned)tm.tm_min % 100, (unsigned)tm.tm_sec % 100);
}

static const char *worker_date(worker *w)
{
    time_t t = time(NULL);
    if (t != w->date_at || !w->date[0]) {
        http_date(w->date, sizeof w->date, t);
        w->date_at = t;
    }
    return w->date;
}

/* Bounded string builder: `bad` latches when something did not fit. */
typedef struct sb {
    char *p;
    size_t len, cap;
    int bad;
} sb;

static void sb_add(sb *b, const char *s, size_t n)
{
    if (b->bad || n > b->cap - b->len) {
        b->bad = 1;
        return;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
}

static void sb_str(sb *b, const char *s) { sb_add(b, s, strlen(s)); }

static void sb_u64(sb *b, uint64_t v)
{
    char t[24];
    int n = snprintf(t, sizeof t, "%llu", (unsigned long long)v);
    sb_add(b, t, (size_t)n);
}

static void sb_line(sb *b, const char *name, const char *value)
{
    sb_str(b, name);
    sb_add(b, ": ", 2);
    sb_str(b, value);
    sb_add(b, "\r\n", 2);
}

static int fd_setup(int fd) /* non-blocking, close-on-exec */
{
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return -1;
    return fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static int sock_setup(int fd)
{
    int one = 1;
#ifdef SO_NOSIGPIPE
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) < 0) {
#ifndef MSG_NOSIGNAL
        return -1;
#endif
    }
#endif
#ifdef TCP_NODELAY
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#endif
    (void)one;
    return 0;
}

static void pipe_poke(int fd)
{
    int e = errno;
    ssize_t k;
    do k = write(fd, "x", 1);
    while (k < 0 && errno == EINTR);
    errno = e; /* EAGAIN: a wake is already pending */
}

static void pipe_drain(int fd)
{
    char tmp[64];
    while (read(fd, tmp, sizeof tmp) > 0) {}
}

/* 1 ready, 0 timed out (deadline: absolute ms), -1 poll error. */
static int wait_fd(int fd, short events, long long deadline)
{
    for (;;) {
        struct pollfd p;
        long long left = deadline - now_ms();
        int rc;
        if (left <= 0) return 0;
        p.fd = fd;
        p.events = events;
        p.revents = 0;
        rc = poll(&p, 1, left > INT_MAX ? INT_MAX : (int)left);
        if (rc > 0) return 1;
        if (rc < 0 && errno != EINTR) return -1;
    }
}

static int front_cancelled(ok_front *f)
{
    int v;
    pthread_mutex_lock(&f->mu);
    v = f->cancel;
    pthread_mutex_unlock(&f->mu);
    return v;
}

static int front_stopping(ok_front *f)
{
    int v;
    pthread_mutex_lock(&f->mu);
    v = f->stopping;
    pthread_mutex_unlock(&f->mu);
    return v;
}

/* ---- client socket I/O (worker) ------------------------------------------- */

/* > 0 bytes, or OK_FRONT_E_CLOSED / OK_FRONT_E_TIMEOUT. */
static long cl_recv(ok_front_req *r, char *buf, size_t cap)
{
    ok_front *f = r->f;
    long long deadline = now_ms() + f->cfg.io_timeout_ms;
    if (r->read_deadline && r->read_deadline < deadline) deadline = r->read_deadline;
    for (;;) {
        ssize_t n = recv(r->c->fd, buf, cap, 0);
        int rc;
        if (n > 0) return (long)n;
        if (n == 0) return OK_FRONT_E_CLOSED;
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return OK_FRONT_E_CLOSED;
        rc = wait_fd(r->c->fd, POLLIN, deadline);
        if (rc < 0 || front_cancelled(f)) return OK_FRONT_E_CLOSED;
        if (rc == 0) return OK_FRONT_E_TIMEOUT;
    }
}

static void iov_skip(struct iovec **iov, int *cnt, size_t k)
{
    while (*cnt > 0 && k >= (*iov)->iov_len) {
        k -= (*iov)->iov_len;
        (*iov)++;
        (*cnt)--;
    }
    if (*cnt > 0) {
        (*iov)->iov_base = (char *)(*iov)->iov_base + k;
        (*iov)->iov_len -= k;
    }
}

/* Writes all of iov to the client, waiting at most io_timeout_ms without
 * progress. 0, or the (sticky) negative result. iov is consumed. */
static int cl_writev(ok_front_res *s, struct iovec *iov, int cnt)
{
    ok_front_req *r = s->req;
    ok_front *f = r->f;
    long long deadline;
    if (s->failed) return s->failed;
    deadline = now_ms() + f->cfg.io_timeout_ms;
    for (;;) {
        struct msghdr m;
        ssize_t n;
        int rc;
        iov_skip(&iov, &cnt, 0);
        if (cnt <= 0) return 0;
        memset(&m, 0, sizeof m);
        m.msg_iov = iov;
        m.msg_iovlen = cnt;
        n = sendmsg(r->c->fd, &m, SEND_FLAGS);
        if (n > 0) {
            iov_skip(&iov, &cnt, (size_t)n);
            deadline = now_ms() + f->cfg.io_timeout_ms;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) return s->failed = OK_FRONT_E_CLOSED;
        rc = wait_fd(r->c->fd, POLLOUT, deadline);
        if (rc < 0 || front_cancelled(f)) return s->failed = OK_FRONT_E_CLOSED;
        if (rc == 0) return s->failed = OK_FRONT_E_TIMEOUT;
    }
}

static int cl_write(ok_front_res *s, const char *p, size_t n)
{
    struct iovec v;
    v.iov_base = (void *)(uintptr_t)p;
    v.iov_len = n;
    return cl_writev(s, &v, 1);
}

/* ---- chunked decoding ------------------------------------------------------ */

static int hexval(unsigned char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

/* Decodes chunked framing from in[0..n) into out[0..cap); out may be `in`
 * (output never overtakes input). *used / *made: bytes consumed / produced.
 * 0: needs more input or more room; 1: the last chunk and the trailer
 * section are complete; -1: malformed. Sizes are 1..16 hex digits followed
 * by CRLF; chunk extensions are refused; trailers are checked, bounded and
 * dropped. */
static int chunked_feed(chunked *d, const char *in, size_t n, size_t *used, char *out,
                        size_t cap, size_t *made)
{
    size_t i = 0, o = 0;
    int rc = 0;
    while (i < n) {
        unsigned char ch = (unsigned char)in[i];
        if (d->state == CH_DATA) {
            size_t take = n - i;
            if (take > d->left) take = (size_t)d->left;
            if (take > cap - o) take = cap - o;
            if (!take) break; /* no room */
            memmove(out + o, in + i, take);
            o += take;
            i += take;
            d->left -= take;
            if (!d->left) d->state = CH_DATA_CR;
            continue;
        }
        i++;
        switch (d->state) {
        case CH_SIZE: {
            int v = hexval(ch);
            if (v >= 0 && d->digits < 16) {
                d->left = (d->left << 4) | (uint64_t)v;
                d->digits++;
            } else if (ch == '\r' && d->digits) {
                d->state = CH_SIZE_LF;
            } else {
                rc = -1;
            }
            break;
        }
        case CH_SIZE_LF:
            if (ch != '\n') rc = -1;
            else if (d->left) d->state = CH_DATA;
            else d->state = CH_TRAILER, d->line = 0;
            break;
        case CH_DATA_CR:
            if (ch != '\r') rc = -1;
            else d->state = CH_DATA_LF;
            break;
        case CH_DATA_LF:
            if (ch != '\n') rc = -1;
            else d->state = CH_SIZE, d->digits = 0, d->left = 0;
            break;
        case CH_TRAILER:
            if (++d->trailer > TRAILER_MAX) rc = -1;
            else if (ch == '\r') d->state = d->line ? CH_TRAILER_LF : CH_END_LF;
            else if (ch == '\t' || (ch >= 0x20 && ch != 0x7F)) d->line++;
            else rc = -1;
            break;
        case CH_TRAILER_LF:
            if (ch != '\n') rc = -1;
            else d->state = CH_TRAILER, d->line = 0;
            break;
        case CH_END_LF:
            if (ch != '\n') rc = -1;
            else d->state = CH_DONE, rc = 1;
            break;
        default:
            rc = -1;
            break;
        }
        if (rc) break;
    }
    *used = i;
    *made = o;
    return rc;
}

/* ---- request body ----------------------------------------------------------- */

/* > 0 decoded bytes, 0 at the end of the body, or a sticky OK_FRONT_E_*. */
static long body_read(ok_front_req *r, char *buf, size_t cap)
{
    conn *c = r->c;
    worker *w = r->w;
    if (r->body_err) return r->body_err;
    if (r->body_mode == B_NONE || r->body_done || !cap) return 0;
    if (r->body_mode == B_LENGTH && (uint64_t)r->length > r->body_limit)
        return r->body_err = OK_FRONT_E_TOO_LARGE;
    if (cap > MAX_READ) cap = MAX_READ;
    if (r->expect) {
        r->expect = 0;
        if (!r->res->started) {
            int rc = cl_write(r->res, "HTTP/1.1 100 Continue\r\n\r\n", 25);
            if (rc) return r->body_err = rc;
        }
    }
    if (r->body_mode == B_LENGTH) {
        size_t want = cap, pre = c->len - r->rpos;
        long n;
        if (want > r->remaining) want = (size_t)r->remaining;
        if (pre) {
            if (pre < want) want = pre;
            memcpy(buf, c->buf + r->rpos, want);
            r->rpos += want;
            n = (long)want;
        } else {
            n = cl_recv(r, buf, want);
            if (n < 0) return r->body_err = (int)n;
        }
        r->remaining -= (uint64_t)n;
        r->body_read += (uint64_t)n;
        if (!r->remaining) r->body_done = 1;
        return n;
    }
    for (;;) {
        const char *src;
        size_t avail, used, made;
        int rc, pre = r->rpos < c->len;
        if (pre) {
            src = c->buf + r->rpos;
            avail = c->len - r->rpos;
        } else if (w->ipos < w->ilen) {
            src = w->ibuf + w->ipos;
            avail = w->ilen - w->ipos;
        } else {
            /* At most max_head per read: what follows the body (a pipelined
             * request) must fit back into the connection's buffer. */
            long n = cl_recv(r, w->ibuf, r->f->cfg.max_head);
            if (n < 0) return r->body_err = (int)n;
            w->ipos = 0;
            w->ilen = (size_t)n;
            continue;
        }
        rc = chunked_feed(&r->ch, src, avail, &used, buf, cap, &made);
        if (pre) r->rpos += used;
        else w->ipos += used;
        if (rc < 0) return r->body_err = OK_FRONT_E_BAD;
        r->body_read += made;
        /* Over the limit, or a chunk announced that cannot fit in what is left. */
        if (r->body_read > r->body_limit ||
            (r->ch.state == CH_DATA && r->ch.left > r->body_limit - r->body_read))
            return r->body_err = OK_FRONT_E_TOO_LARGE;
        if (rc == 1) r->body_done = 1;
        if (made || rc == 1) return (long)made;
    }
}

/* ---- request head ------------------------------------------------------------ */

/* The CR of the CRLF ending the line that starts at p, or NULL. */
static char *line_end(char *p, char *end)
{
    char *nl = memchr(p, '\n', (size_t)(end - p));
    if (!nl || nl == p || nl[-1] != '\r') return NULL;
    return nl - 1;
}

/* Splits "name: value" lines in place until the empty line. Returns the
 * number of headers, -1 if malformed, -2 if more than `max`. *pp moves past
 * the empty line. */
static int parse_fields(char **pp, char *end, hdr *h, unsigned max)
{
    char *p = *pp;
    unsigned n = 0;
    for (;;) {
        char *le, *colon, *v, *ve;
        if (p >= end || !(le = line_end(p, end))) return -1;
        if (le == p) {
            *pp = p + 2;
            return (int)n;
        }
        if (n == max) return -2;
        colon = memchr(p, ':', (size_t)(le - p));
        /* Also refuses folded lines and whitespace before the colon. */
        if (!colon || !token_ok(p, (size_t)(colon - p))) return -1;
        v = colon + 1;
        ve = le;
        while (v < ve && (*v == ' ' || *v == '\t')) v++;
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
        if (!value_ok(v, (size_t)(ve - v), 0)) return -1;
        *colon = '\0';
        *ve = '\0';
        h[n].name = p;
        h[n].value = v;
        n++;
        p = le + 2;
    }
}

/* 1..18 decimal digits (so the value fits in int64_t). */
static int parse_length(const char *s, uint64_t *out)
{
    size_t n = strlen(s), i;
    uint64_t v = 0;
    if (!n || n > 18) return -1;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    *out = v;
    return 0;
}

/* Parses and checks the head in b[0..n) in place. 0, or the HTTP status to
 * refuse the request with. */
static int parse_head(ok_front_req *r, char *b, size_t n)
{
    ok_front *f = r->f;
    char *end = b + n, *p = b, *le, *sp1, *sp2, *q;
    const char *host = NULL, *cl = NULL, *te = NULL, *expect = NULL;
    unsigned n_host = 0, n_cl = 0, n_te = 0, n_expect = 0, i;
    size_t tl, pl;
    int close = 0, nh;

    le = line_end(p, end);
    if (!le) return 400;
    sp1 = memchr(p, ' ', (size_t)(le - p));
    if (!sp1 || sp1 - p > 32 || !token_ok(p, (size_t)(sp1 - p))) return 400;
    sp2 = memchr(sp1 + 1, ' ', (size_t)(le - sp1 - 1));
    if (!sp2) return 400;
    tl = (size_t)(sp2 - sp1 - 1);
    if (tl > f->cfg.max_target) return 414;
    q = sp2 + 1;
    if (le - q != 8 || memcmp(q, "HTTP/", 5) || q[5] < '0' || q[5] > '9' || q[6] != '.' ||
        q[7] < '0' || q[7] > '9')
        return 400;
    if (q[5] != '1' || q[7] > '1') return 505; /* HTTP/1.0 and HTTP/1.1 only */
    r->minor = (unsigned)(q[7] - '0');
    if (!target_ok(sp1 + 1, tl)) return 400;
    *sp1 = '\0';
    *sp2 = '\0';
    r->method = p;
    r->target = sp1 + 1;
    q = memchr(r->target, '?', tl);
    pl = q ? (size_t)(q - r->target) : tl;
    memcpy(r->w->tpath, r->target, pl);
    r->w->tpath[pl] = '\0';
    r->path = r->w->tpath;
    r->query = q ? q + 1 : "";

    p = le + 2;
    nh = parse_fields(&p, end, r->headers, OK_FRONT_MAX_HEADERS);
    if (nh == -2) return 431;
    if (nh < 0 || p != end) return 400;
    r->n_headers = (unsigned)nh;

    for (i = 0; i < r->n_headers; i++) {
        const char *nm = r->headers[i].name, *val = r->headers[i].value;
        if (ieq(nm, "host")) n_host++, host = val;
        else if (ieq(nm, "content-length")) n_cl++, cl = val;
        else if (ieq(nm, "transfer-encoding")) n_te++, te = val;
        else if (ieq(nm, "expect")) n_expect++, expect = val;
        else if (ieq(nm, "connection") && list_has_token(val, "close")) close = 1;
    }
    r->keepalive = r->minor >= 1 && !close;
    if (n_host > 1 || (!n_host && r->minor >= 1) || (n_host && !host_ok(host))) return 400;
    if (f->cfg.hosts) {
        const char *const *h = f->cfg.hosts;
        for (; n_host && *h; h++)
            if (ieq(*h, host)) break;
        if (!n_host || !*h) return 421;
    }
    if (!strcmp(r->method, "CONNECT") || !strcmp(r->method, "TRACE")) return 405;
    if (n_te) {
        /* A second framing header, in any spelling, is how smuggling starts. */
        if (n_te > 1 || n_cl || r->minor < 1) return 400;
        if (!ieq(te, "chunked")) return 501;
        r->body_mode = B_CHUNKED;
        r->length = -1;
    } else if (n_cl) {
        uint64_t v;
        if (n_cl > 1 || parse_length(cl, &v) < 0) return 400;
        r->has_cl = 1;
        r->length = (int64_t)v;
        if (v > f->cfg.max_body) return 413;
        if (v) {
            r->body_mode = B_LENGTH;
            r->remaining = v;
        }
    }
    if (n_expect && r->minor >= 1) {
        if (n_expect > 1 || !ieq(expect, "100-continue")) return 417;
        r->expect = r->body_mode != B_NONE;
    }
    r->body_limit = f->cfg.max_body;
    return 0;
}

/* ---- request accessors ------------------------------------------------------- */

const char *ok_front_req_method(const ok_front_req *r) { return r && r->method ? r->method : ""; }
const char *ok_front_req_path(const ok_front_req *r) { return r && r->path ? r->path : ""; }
const char *ok_front_req_query(const ok_front_req *r) { return r && r->query ? r->query : ""; }
const char *ok_front_req_target(const ok_front_req *r) { return r && r->target ? r->target : ""; }
const char *ok_front_req_peer(const ok_front_req *r) { return r ? r->c->peer : ""; }

const char *ok_front_req_header(const ok_front_req *r, const char *name)
{
    unsigned i;
    if (!r || !name) return NULL;
    for (i = 0; i < r->n_headers; i++)
        if (ieq(r->headers[i].name, name)) return r->headers[i].value;
    return NULL;
}

unsigned ok_front_req_header_count(const ok_front_req *r, const char *name)
{
    unsigned i, n = 0;
    if (!r || !name) return 0;
    for (i = 0; i < r->n_headers; i++)
        if (ieq(r->headers[i].name, name)) n++;
    return n;
}

unsigned ok_front_req_headers(const ok_front_req *r) { return r ? r->n_headers : 0; }

int ok_front_req_header_at(const ok_front_req *r, unsigned i, const char **name,
                           const char **value)
{
    if (!r || i >= r->n_headers) return OK_FRONT_E_INVALID;
    if (name) *name = r->headers[i].name;
    if (value) *value = r->headers[i].value;
    return OK_FRONT_OK;
}

int ok_front_req_cookie(const ok_front_req *r, const char *name, char *out, size_t cap)
{
    const char *p, *found = NULL;
    size_t nl, flen = 0;
    if (out && cap) out[0] = '\0';
    if (!r || !name || !*name || !out || !cap) return OK_FRONT_E_INVALID;
    switch (ok_front_req_header_count(r, "cookie")) {
    case 0: return OK_FRONT_E_NOT_FOUND;
    case 1: break;
    default: return OK_FRONT_E_BAD;
    }
    nl = strlen(name);
    p = ok_front_req_header(r, "cookie");
    while (*p) {
        const char *s, *e;
        while (*p == ' ' || *p == '\t' || *p == ';') p++;
        s = p;
        while (*p && *p != ';') p++;
        e = p;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
        if ((size_t)(e - s) > nl && s[nl] == '=' && !memcmp(s, name, nl)) {
            if (found) return OK_FRONT_E_BAD;
            found = s + nl + 1;
            flen = (size_t)(e - found);
        }
    }
    if (!found) return OK_FRONT_E_NOT_FOUND;
    if (flen >= 2 && found[0] == '"' && found[flen - 1] == '"') {
        found++;
        flen -= 2;
    }
    if (flen >= cap) return OK_FRONT_E_TOO_LARGE;
    memcpy(out, found, flen);
    out[flen] = '\0';
    return OK_FRONT_OK;
}

int64_t ok_front_req_body_length(const ok_front_req *r) { return r ? r->length : 0; }

long ok_front_req_read(ok_front_req *r, void *buf, size_t cap)
{
    if (!r || !buf || !cap) return OK_FRONT_E_INVALID;
    return body_read(r, buf, cap);
}

int ok_front_req_read_all(ok_front_req *r, void *buf, size_t cap, size_t *len)
{
    char *b = buf;
    size_t n = 0;
    if (len) *len = 0;
    if (!r || !buf || !cap) return OK_FRONT_E_INVALID;
    b[0] = '\0';
    if (r->body_err) return r->body_err;
    /* A declared length that cannot fit is refused before reading anything. */
    if (r->body_mode == B_LENGTH && !r->body_done && r->remaining > cap - 1)
        return OK_FRONT_E_TOO_LARGE;
    for (;;) {
        long k;
        if (n == cap - 1) {
            char extra;
            k = body_read(r, &extra, 1); /* full: fine only if the body ends here */
            if (k > 0) k = r->body_err = OK_FRONT_E_TOO_LARGE;
        } else {
            k = body_read(r, b + n, cap - 1 - n);
        }
        if (k < 0) {
            b[0] = '\0';
            return (int)k;
        }
        if (k == 0) break;
        n += (size_t)k;
    }
    b[n] = '\0';
    if (len) *len = n;
    return OK_FRONT_OK;
}

int ok_front_req_cancelled(const ok_front_req *r)
{
    char ch;
    ssize_t k;
    if (!r) return 1;
    if (front_cancelled(r->f)) return 1;
    if (POLL_FIN) {
        struct pollfd p;
        p.fd = r->c->fd;
        p.events = POLL_FIN;
        p.revents = 0;
        if (poll(&p, 1, 0) > 0 && (p.revents & (POLL_FIN | POLLERR | POLLHUP | POLLNVAL))) return 1;
    }
    do k = recv(r->c->fd, &ch, 1, MSG_PEEK);
    while (k < 0 && errno == EINTR);
    if (k == 0) return 1; /* FIN: the client is gone (or half-closed) */
    return k < 0 && errno != EAGAIN && errno != EWOULDBLOCK;
}

int ok_front_path_ok(const char *path)
{
    size_t i;
    if (!path || path[0] != '/' || !path[1]) return 0;
    for (i = 0; path[i]; i++) {
        unsigned char ch = (unsigned char)path[i];
        if (ch == '/') {
            if (!path[i + 1] || path[i + 1] == '/' || path[i + 1] == '.') return 0;
        } else if (!((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') ||
                     (ch >= 'a' && ch <= 'z') || ch == '.' || ch == '_' || ch == '-')) {
            return 0;
        }
    }
    return 1;
}

/* ---- responses ------------------------------------------------------------------ */

static int status_ok(int status) { return status >= 200 && status <= 599; }
static int no_body_status(int status) { return status == 204 || status == 304; }

static int type_ok(const char *type)
{
    size_t n = strlen(type);
    return n && n <= MAX_TYPE && value_ok(type, n, 1) && !memchr(type, '\t', n);
}

/* Whether the handler added a header `name`. */
static int res_has_header(const ok_front_res *s, const char *name)
{
    const char *p = s->req->w->hbuf, *end = p + s->hlen;
    while (p < end) {
        const char *colon = memchr(p, ':', (size_t)(end - p));
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        if (!colon || !nl) break;
        if (ieqn(p, (size_t)(colon - p), name)) return 1;
        p = nl + 1;
    }
    return 0;
}

/* Decides, before a head is written, whether it announces "close". */
static void res_decide_close(ok_front_res *s)
{
    ok_front_req *r = s->req;
    ok_front *f = r->f;
    if (s->force_close || !r->keepalive || r->body_err ||
        r->c->served + 1 >= f->cfg.keepalive_requests || front_stopping(f)) {
        s->close = 1;
    } else if (r->body_mode != B_NONE && !r->body_done) {
        /* A short unread Content-Length body is read off after the response;
         * anything else (unsent 100-continue body, chunked, large) closes. */
        if (r->expect || r->body_mode != B_LENGTH || r->remaining > DRAIN_MAX) s->close = 1;
    }
}

/* Head of a response the front writes itself (not a relay), into w->head. */
static size_t res_head(ok_front_res *s, int status, const char *type, int framing,
                       uint64_t length)
{
    worker *w = s->req->w;
    const char *rs = reason_of(status);
    sb b = { NULL, 0, HEAD_BUF, 0 };
    b.p = w->head;
    sb_str(&b, "HTTP/1.1 ");
    sb_u64(&b, (uint64_t)status);
    sb_add(&b, " ", 1);
    sb_str(&b, rs ? rs : "Status");
    sb_add(&b, "\r\n", 2);
    sb_line(&b, "Date", worker_date(w));
    if (type) sb_line(&b, "Content-Type", type);
    if (framing == R_FIXED) {
        sb_str(&b, "Content-Length: ");
        sb_u64(&b, length);
        sb_add(&b, "\r\n", 2);
    } else if (framing == R_CHUNKED) {
        sb_str(&b, "Transfer-Encoding: chunked\r\n");
    }
    if (!res_has_header(s, "x-content-type-options")) sb_str(&b, "X-Content-Type-Options: nosniff\r\n");
    sb_add(&b, w->hbuf, s->hlen);
    if (s->close) sb_str(&b, "Connection: close\r\n");
    sb_add(&b, "\r\n", 2);
    return b.bad ? 0 : b.len;
}

int ok_front_res_header(ok_front_res *s, const char *name, const char *value)
{
    static const char *const reserved[] = { "content-length", "transfer-encoding", "connection",
                                            "keep-alive", "upgrade", "trailer", "te", "date",
                                            "content-type", NULL };
    size_t nl, vl;
    char *p;
    if (!s || s->started || !name || !value) return OK_FRONT_E_INVALID;
    nl = strlen(name);
    vl = strlen(value);
    if (!token_ok(name, nl) || !value_ok(value, vl, 1) || list_match(reserved, name))
        return OK_FRONT_E_INVALID;
    if (s->n_headers >= OK_FRONT_MAX_RES_HEADERS ||
        nl + vl + 4 > OK_FRONT_MAX_RES_HEADER_BYTES - s->hlen)
        return OK_FRONT_E_INVALID;
    p = s->req->w->hbuf + s->hlen;
    memcpy(p, name, nl);
    memcpy(p + nl, ": ", 2);
    memcpy(p + nl + 2, value, vl);
    memcpy(p + nl + 2 + vl, "\r\n", 2);
    s->hlen += nl + vl + 4;
    s->n_headers++;
    return OK_FRONT_OK;
}

int ok_front_res_cookie(ok_front_res *s, const ok_front_cookie *c)
{
    char line[MAX_COOKIE_LINE];
    const char *path;
    sb b = { NULL, 0, sizeof line - 1, 0 };
    size_t i, n;
    b.p = line;
    if (!s || !c || !c->name || !c->value || !token_ok(c->name, strlen(c->name)))
        return OK_FRONT_E_INVALID;
    for (i = 0; c->value[i]; i++) { /* RFC 6265 cookie-octet */
        unsigned char ch = (unsigned char)c->value[i];
        if (ch <= 0x20 || ch >= 0x7F || ch == '"' || ch == ',' || ch == ';' || ch == '\\')
            return OK_FRONT_E_INVALID;
    }
    path = c->path ? c->path : "/";
    n = strlen(path);
    if (path[0] != '/' || !value_ok(path, n, 1) || memchr(path, ';', n) || memchr(path, '\t', n))
        return OK_FRONT_E_INVALID;
    if (c->domain) {
        if (!c->domain[0]) return OK_FRONT_E_INVALID;
        for (i = 0; c->domain[i]; i++) {
            unsigned char ch = (unsigned char)c->domain[i];
            if (!((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                  ch == '.' || ch == '-'))
                return OK_FRONT_E_INVALID;
        }
    }
    if ((c->flags & OK_FRONT_COOKIE_SAMESITE_NONE) &&
        (!(c->flags & OK_FRONT_COOKIE_SECURE) || (c->flags & OK_FRONT_COOKIE_SAMESITE_STRICT)))
        return OK_FRONT_E_INVALID;
    sb_str(&b, c->name);
    sb_add(&b, "=", 1);
    sb_str(&b, c->value);
    sb_str(&b, "; Path=");
    sb_str(&b, path);
    if (c->domain) {
        sb_str(&b, "; Domain=");
        sb_str(&b, c->domain);
    }
    if (c->max_age) {
        sb_str(&b, "; Max-Age=");
        sb_u64(&b, c->max_age > 0 ? (uint64_t)c->max_age : 0);
    }
    if (c->flags & OK_FRONT_COOKIE_HTTP_ONLY) sb_str(&b, "; HttpOnly");
    if (c->flags & OK_FRONT_COOKIE_SECURE) sb_str(&b, "; Secure");
    sb_str(&b, (c->flags & OK_FRONT_COOKIE_SAMESITE_NONE) ? "; SameSite=None"
               : (c->flags & OK_FRONT_COOKIE_SAMESITE_STRICT) ? "; SameSite=Strict"
               : "; SameSite=Lax");
    if (b.bad) return OK_FRONT_E_INVALID;
    line[b.len] = '\0';
    return ok_front_res_header(s, "Set-Cookie", line);
}

int ok_front_res_send(ok_front_res *s, int status, const char *type, const void *body,
                      size_t len)
{
    struct iovec v[2];
    size_t hl;
    int rc;
    if (!s || s->started || !status_ok(status) || (type && !type_ok(type)) ||
        (len && (!body || !type || no_body_status(status))))
        return OK_FRONT_E_INVALID;
    if (s->failed) return s->failed;
    res_decide_close(s);
    hl = res_head(s, status, type, no_body_status(status) ? R_NONE : R_FIXED, len);
    if (!hl) return OK_FRONT_E_INVALID;
    s->started = 1;
    s->status = status;
    s->mode = R_FIXED;
    v[0].iov_base = s->req->w->head;
    v[0].iov_len = hl;
    v[1].iov_base = (void *)(uintptr_t)body;
    v[1].iov_len = s->head_only ? 0 : len;
    rc = cl_writev(s, v, 2);
    if (!rc) s->done = 1;
    return rc;
}

int ok_front_res_error(ok_front_res *s, int status)
{
    char body[96];
    const char *rs = reason_of(status);
    int n;
    if (!s || !status_ok(status)) return OK_FRONT_E_INVALID;
    if (no_body_status(status)) return ok_front_res_send(s, status, NULL, NULL, 0);
    n = snprintf(body, sizeof body, "%d %s\n", status, rs ? rs : "Status");
    return ok_front_res_send(s, status, "text/plain; charset=utf-8", body, (size_t)n);
}

int ok_front_res_redirect(ok_front_res *s, int status, const char *location)
{
    int rc;
    if (!s || s->started || !location || !location[0] ||
        (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) ||
        !visible_ok(location, strlen(location)))
        return OK_FRONT_E_INVALID;
    rc = ok_front_res_header(s, "Location", location);
    if (rc) return rc;
    return ok_front_res_send(s, status, NULL, NULL, 0);
}

int ok_front_res_file(ok_front_res *s, int status, const char *type, const char *path)
{
    struct stat st;
    worker *w;
    uint64_t left;
    size_t hl;
    int fd, rc;
    if (!s || s->started || !path || !type || !type_ok(type) || !status_ok(status) ||
        no_body_status(status))
        return OK_FRONT_E_INVALID;
    if (s->failed) return s->failed;
    w = s->req->w;
    do fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return OK_FRONT_E_NOT_FOUND;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return OK_FRONT_E_NOT_FOUND;
    }
    left = (uint64_t)st.st_size;
    res_decide_close(s);
    hl = res_head(s, status, type, R_FIXED, left);
    if (!hl) {
        close(fd);
        return OK_FRONT_E_INVALID;
    }
    s->started = 1;
    s->status = status;
    s->mode = R_FIXED;
    rc = cl_write(s, w->head, hl);
    while (!rc && left && !s->head_only) {
        ssize_t n = read(fd, w->io, left < IO_BUF ? (size_t)left : IO_BUF);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { /* shorter than announced: the response cannot be completed */
            rc = s->failed = OK_FRONT_E_CLOSED;
            break;
        }
        rc = cl_write(s, w->io, (size_t)n);
        left -= (uint64_t)n;
    }
    close(fd);
    if (!rc) s->done = 1;
    return rc;
}

int ok_front_res_begin(ok_front_res *s, int status, const char *type)
{
    size_t hl;
    int mode;
    if (!s || s->started || !status_ok(status) || no_body_status(status) ||
        (type && !type_ok(type)))
        return OK_FRONT_E_INVALID;
    if (s->failed) return s->failed;
    mode = s->req->minor >= 1 ? R_CHUNKED : R_UNTIL_CLOSE;
    if (mode == R_UNTIL_CLOSE) s->force_close = 1;
    res_decide_close(s);
    hl = res_head(s, status, type, mode, 0);
    if (!hl) return OK_FRONT_E_INVALID;
    s->started = 1;
    s->status = status;
    s->mode = mode;
    return cl_write(s, s->req->w->head, hl);
}

/* One piece of a streamed body, in the response's framing. */
static int res_body_write(ok_front_res *s, const char *data, size_t len)
{
    struct iovec v[3];
    char size[24];
    int n;
    if (s->mode != R_CHUNKED) return cl_write(s, data, len);
    n = snprintf(size, sizeof size, "%zx\r\n", len);
    v[0].iov_base = size;
    v[0].iov_len = (size_t)n;
    v[1].iov_base = (void *)(uintptr_t)data;
    v[1].iov_len = len;
    v[2].iov_base = (void *)(uintptr_t)"\r\n";
    v[2].iov_len = 2;
    return cl_writev(s, v, 3);
}

/* Completes a streamed response (the last chunk). */
static int res_end(ok_front_res *s)
{
    if (s->done) return 0;
    if (s->failed) return s->failed;
    if (s->mode == R_CHUNKED && !s->head_only) {
        int rc = cl_write(s, "0\r\n\r\n", 5);
        if (rc) return rc;
    }
    s->done = 1;
    return 0;
}

int ok_front_res_write(ok_front_res *s, const void *data, size_t len)
{
    if (!s || !s->started || (s->mode != R_CHUNKED && s->mode != R_UNTIL_CLOSE) || (len && !data))
        return OK_FRONT_E_INVALID;
    if (s->failed) return s->failed;
    if (s->done) return OK_FRONT_E_INVALID;
    if (!len || s->head_only) return OK_FRONT_OK;
    return res_body_write(s, data, len);
}

int ok_front_res_started(const ok_front_res *s) { return s && s->started; }

/* ---- relay ------------------------------------------------------------------------ */

/* Client request headers that never reach the upstream. */
static const char *const k_req_drop[] = {
    "host", "content-length", "transfer-encoding", "connection", "keep-alive", "proxy-*",
    "te", "trailer", "upgrade", "expect",
    "forwarded", "x-forwarded-*", "x-real-ip",
    /* Next.js internals a client must not be able to set */
    "x-middleware-*", "x-invoke-*", "x-matched-path", "x-now-route-matches",
    "x-prerender-revalidate*", "x-next-revalidat*", "x-nextjs-internal*", "next-resume",
    NULL
};
/* Upstream response headers that never reach the client. */
static const char *const k_res_drop[] = { "connection", "keep-alive", "proxy-connection",
                                          "proxy-authenticate", "transfer-encoding", "te",
                                          "trailer", "upgrade", "content-length", NULL };
/* Names the caller may not put in ok_front_upstream.set. */
static const char *const k_set_reserved[] = { "host", "content-length", "transfer-encoding",
                                              "connection", "keep-alive", "proxy-connection",
                                              "upgrade", "trailer", "te", "expect", NULL };

static int req_header_dropped(const ok_front_req *r, const ok_front_upstream *up,
                              const char *name)
{
    size_t i;
    if (up->flags & OK_FRONT_UP_EXACT) return 1;
    if (!ieq(name, "x-middleware-prefetch") && flist_match(k_req_drop, name)) return 1;
    if (nominated(r->headers, r->n_headers, name)) return 1;
    if (flist_match(up->strip, name)) return 1;
    for (i = 0; i < up->n_set; i++)
        if (feq(up->set[i].name, name)) return 1;
    return 0;
}

static void up_close(ok_front_req *r)
{
    ok_front *f = r->f;
    pthread_mutex_lock(&f->mu);
    if (r->c->up_fd >= 0) {
        close(r->c->up_fd);
        r->c->up_fd = -1;
    }
    pthread_mutex_unlock(&f->mu);
}

static int up_connect(ok_front_req *r, uint16_t port, unsigned timeout_ms)
{
    ok_front *f = r->f;
    struct sockaddr_in sa;
    socklen_t el;
    int fd, rc, err = 0;
#if defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK)
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
#else
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd >= 0 && fd_setup(fd) < 0) {
        close(fd);
        fd = -1;
    }
#endif
    if (fd < 0) return OK_FRONT_E_UPSTREAM_CONNECT;
    if (sock_setup(fd) < 0) {
        close(fd);
        return OK_FRONT_E_UPSTREAM_CONNECT;
    }
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* the only address a relay may reach */
    rc = connect(fd, (struct sockaddr *)&sa, sizeof sa);
    if (rc < 0 && (errno == EINPROGRESS || errno == EINTR)) {
        el = sizeof err;
        if (wait_fd(fd, POLLOUT, now_ms() + timeout_ms) == 1 &&
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && !err)
            rc = 0;
    }
    if (rc < 0) {
        close(fd);
        return OK_FRONT_E_UPSTREAM_CONNECT;
    }
    pthread_mutex_lock(&f->mu);
    if (f->cancel) {
        pthread_mutex_unlock(&f->mu);
        close(fd);
        return OK_FRONT_E_CLOSED;
    }
    r->c->up_fd = fd;
    pthread_mutex_unlock(&f->mu);
    return 0;
}

/* Writes iov to the upstream. 0 when all of it was taken; negative
 * OK_FRONT_E_*; with `body`, 1 when the upstream answers (or resets) before
 * taking everything: the caller stops sending and reads the response. */
static int up_writev(ok_front_req *r, struct iovec *iov, int cnt, unsigned idle_ms, int body)
{
    int fd = r->c->up_fd;
    long long deadline = now_ms() + idle_ms;
    for (;;) {
        struct msghdr m;
        struct pollfd p;
        long long left;
        ssize_t n;
        int rc;
        iov_skip(&iov, &cnt, 0);
        if (cnt <= 0) return 0;
        memset(&m, 0, sizeof m);
        m.msg_iov = iov;
        m.msg_iovlen = cnt;
        n = sendmsg(fd, &m, SEND_FLAGS);
        if (n > 0) {
            iov_skip(&iov, &cnt, (size_t)n);
            deadline = now_ms() + idle_ms;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) return body ? 1 : OK_FRONT_E_UPSTREAM;
        left = deadline - now_ms();
        if (left <= 0) return OK_FRONT_E_UPSTREAM_TIMEOUT;
        p.fd = fd;
        p.events = (short)(POLLOUT | (body ? POLLIN : 0));
        p.revents = 0;
        rc = poll(&p, 1, left > INT_MAX ? INT_MAX : (int)left);
        if (rc < 0 && errno != EINTR) return OK_FRONT_E_UPSTREAM;
        if (front_cancelled(r->f)) return OK_FRONT_E_CLOSED;
        if (rc > 0 && body && (p.revents & POLLIN) && !(p.revents & POLLOUT)) return 1;
    }
}

/* Waits for upstream input while watching the client. 1: the upstream is
 * readable (or closed); 0: `deadline` passed; OK_FRONT_E_CLOSED: the client
 * went away or the server is cancelling. */
static int relay_wait(ok_front_req *r, long long deadline)
{
    for (;;) {
        struct pollfd p[2];
        long long left = deadline - now_ms();
        int rc;
        if (left <= 0) return 0;
        p[0].fd = r->c->up_fd;
        p[0].events = POLLIN;
        p[0].revents = 0;
        p[1].fd = r->c->fd;
        /* errors and hang-ups are always reported; the FIN too where POLL_FIN exists */
        p[1].events = (short)((r->client_data ? 0 : POLLIN) | POLL_FIN);
        p[1].revents = 0;
        rc = poll(p, 2, left > INT_MAX ? INT_MAX : (int)left);
        if (rc < 0 && errno != EINTR) return OK_FRONT_E_CLOSED;
        if (front_cancelled(r->f)) return OK_FRONT_E_CLOSED;
        if (rc <= 0) continue;
        if (p[1].revents & (POLLERR | POLLHUP | POLLNVAL | POLL_FIN)) return OK_FRONT_E_CLOSED;
        if (p[1].revents & POLLIN) {
            char ch;
            ssize_t k;
            do k = recv(r->c->fd, &ch, 1, MSG_PEEK);
            while (k < 0 && errno == EINTR);
            if (k == 0) return OK_FRONT_E_CLOSED; /* FIN: nobody is left to answer */
            if (k > 0) r->client_data = 1;        /* a pipelined request, or unread body */
            else if (errno != EAGAIN && errno != EWOULDBLOCK) return OK_FRONT_E_CLOSED;
        }
        if (p[0].revents) return 1;
    }
}

/* Length of the first head (through its empty line) in b[0..n), 0 if incomplete. */
static size_t head_end(const char *b, size_t n, size_t *scanned)
{
    size_t i;
    for (i = *scanned; i + 1 < n; i++) {
        if (b[i] != '\n') continue;
        if (b[i + 1] == '\n') return i + 2;
        if (b[i + 1] == '\r') {
            if (i + 2 >= n) break;
            if (b[i + 2] == '\n') return i + 3;
        }
    }
    *scanned = i;
    return 0;
}

/* Parses one upstream response head in place. 0 or -1. */
static int up_parse(worker *w, char *b, size_t n, uphead *u)
{
    char *end = b + n, *p = b, *le;
    const char *cl = NULL, *te = NULL;
    unsigned n_cl = 0, n_te = 0, i;
    int nh;
    memset(u, 0, sizeof *u);
    le = line_end(p, end);
    if (!le || le - p < 12 || memcmp(p, "HTTP/1.", 7) || p[7] < '0' || p[7] > '9' || p[8] != ' ')
        return -1;
    for (i = 9; i < 12; i++) {
        if (p[i] < '0' || p[i] > '9') return -1;
        u->status = u->status * 10 + (p[i] - '0');
    }
    if (le - p > 12) {
        if (p[12] != ' ' || !value_ok(p + 13, (size_t)(le - p - 13), 0)) return -1;
        u->reason = p + 13;
    } else {
        u->reason = "";
    }
    *le = '\0';
    p = le + 2;
    nh = parse_fields(&p, end, w->uh, UP_MAX_HEADERS);
    if (nh < 0 || p != end) return -1;
    u->n = (unsigned)nh;
    for (i = 0; i < u->n; i++) {
        if (ieq(w->uh[i].name, "content-length")) n_cl++, cl = w->uh[i].value;
        else if (ieq(w->uh[i].name, "transfer-encoding")) n_te++, te = w->uh[i].value;
    }
    if (n_te) {
        if (n_te > 1 || n_cl || !ieq(te, "chunked")) return -1;
        u->chunked = 1;
    } else if (n_cl) {
        if (n_cl > 1 || parse_length(cl, &u->length) < 0) return -1;
        u->has_len = 1;
    }
    return 0;
}

/* Builds the client's response head for a relayed response into w->head.
 * Returns its length, or 0 with *err set. */
static size_t relay_head(ok_front_req *r, ok_front_res *s, const ok_front_upstream *up,
                         const uphead *u, int send_len, uint64_t length, int *err)
{
    worker *w = r->w;
    const char *rs = reason_of(u->status);
    sb b = { NULL, 0, HEAD_BUF, 0 };
    unsigned i;
    int has_date = 0;
    b.p = w->head;
    *err = OK_FRONT_E_UPSTREAM;
    if (!rs) rs = u->reason[0] && value_ok(u->reason, strlen(u->reason), 1) ? u->reason : "Status";
    sb_str(&b, "HTTP/1.1 ");
    sb_u64(&b, (uint64_t)u->status);
    sb_add(&b, " ", 1);
    sb_str(&b, rs);
    sb_add(&b, "\r\n", 2);
    for (i = 0; i < u->n; i++) {
        const char *name = w->uh[i].name, *value = w->uh[i].value;
        if (list_match(k_res_drop, name) || nominated(w->uh, u->n, name) ||
            list_match(up->hide, name))
            continue;
        if (!ieq(name, "set-cookie") && res_has_header(s, name)) continue; /* the handler's wins */
        if (up->filter) {
            const char *v = value;
            if (!up->filter(up->filter_user, u->status, name, &v)) continue;
            if (v != value) {
                if (!v || !value_ok(v, strlen(v), 1)) {
                    *err = OK_FRONT_E_INVALID;
                    return 0;
                }
                value = v;
            }
        }
        if (ieq(name, "date")) has_date = 1;
        sb_line(&b, name, value);
    }
    sb_add(&b, w->hbuf, s->hlen);
    if (!has_date) sb_line(&b, "Date", worker_date(w));
    if (send_len) {
        sb_str(&b, "Content-Length: ");
        sb_u64(&b, length);
        sb_add(&b, "\r\n", 2);
    } else if (s->mode == R_CHUNKED) {
        sb_str(&b, "Transfer-Encoding: chunked\r\n");
    }
    if (s->close) sb_str(&b, "Connection: close\r\n");
    sb_add(&b, "\r\n", 2);
    return b.bad ? 0 : b.len;
}

int ok_front_forward(ok_front_req *r, ok_front_res *s, const ok_front_upstream *up)
{
    ok_front *f;
    worker *w;
    uphead u;
    chunked dec;
    sb b = { NULL, 0, HEAD_BUF, 0 };
    const char *target, *host;
    char *data;
    uint64_t limit, left;
    unsigned connect_ms, head_ms, idle_ms;
    size_t i, ulen = 0, scanned = 0, hl, uhl, have;
    long long deadline;
    int rc, early = 0, umode, nobody, send_len;

    if (!r || !s || !up || !up->port || s->started || r->fwd_sent || (up->n_set && !up->set))
        return OK_FRONT_E_INVALID;
    if (s->failed) return s->failed;
    f = r->f;
    w = r->w;
    connect_ms = up->connect_timeout_ms ? up->connect_timeout_ms : OK_FRONT_DEFAULT_CONNECT_TIMEOUT_MS;
    head_ms = up->head_timeout_ms ? up->head_timeout_ms : OK_FRONT_DEFAULT_UPSTREAM_HEAD_TIMEOUT_MS;
    idle_ms = up->idle_timeout_ms ? up->idle_timeout_ms : OK_FRONT_DEFAULT_UPSTREAM_IDLE_TIMEOUT_MS;
    if (connect_ms > MAX_TIMEOUT_MS || head_ms > MAX_TIMEOUT_MS || idle_ms > MAX_TIMEOUT_MS)
        return OK_FRONT_E_INVALID;
    target = up->target ? up->target : r->target;
    if (up->target && !target_ok(target, strlen(target))) return OK_FRONT_E_INVALID;
    host = up->host ? up->host : ok_front_req_header(r, "host");
    if (up->host && !host_ok(host)) return OK_FRONT_E_INVALID;
    for (i = 0; i < up->n_set; i++) {
        const char *nm = up->set[i].name, *val = up->set[i].value;
        if (!nm || !val || !token_ok(nm, strlen(nm)) || list_match(k_set_reserved, nm) ||
            !value_ok(val, strlen(val), 0))
            return OK_FRONT_E_INVALID;
    }
    if (r->body_err) return r->body_err;
    /* A body the handler has started to read cannot be sent on. */
    if (r->body_mode != B_NONE && (r->body_read || r->body_done)) return OK_FRONT_E_INVALID;
    limit = f->cfg.max_body;
    if (up->max_body && up->max_body < limit) limit = up->max_body;
    r->body_limit = limit;
    if (r->body_mode == B_LENGTH && (uint64_t)r->length > limit) return OK_FRONT_E_TOO_LARGE;

    /* The upstream request head: rebuilt, never copied. */
    b.p = w->head;
    sb_str(&b, r->method);
    sb_add(&b, " ", 1);
    sb_str(&b, target);
    sb_str(&b, " HTTP/1.1\r\nHost: ");
    if (host) {
        sb_str(&b, host);
    } else {
        sb_str(&b, "127.0.0.1:");
        sb_u64(&b, up->port);
    }
    sb_add(&b, "\r\n", 2);
    for (i = 0; i < r->n_headers; i++)
        if (!req_header_dropped(r, up, r->headers[i].name))
            sb_line(&b, r->headers[i].name, r->headers[i].value);
    for (i = 0; i < up->n_set; i++) sb_line(&b, up->set[i].name, up->set[i].value);
    if (r->body_mode == B_CHUNKED) {
        sb_str(&b, "Transfer-Encoding: chunked\r\n");
    } else if (r->has_cl) {
        sb_str(&b, "Content-Length: ");
        sb_u64(&b, (uint64_t)r->length);
        sb_add(&b, "\r\n", 2);
    }
    sb_str(&b, "Connection: close\r\n\r\n");
    if (b.bad) return OK_FRONT_E_INVALID;

    rc = up_connect(r, up->port, connect_ms);
    if (rc) return rc;
    r->fwd_sent = 1; /* from here on the request is never sent again */
    {
        struct iovec v;
        v.iov_base = w->head;
        v.iov_len = b.len;
        rc = up_writev(r, &v, 1, idle_ms, 0);
    }
    /* The request body: one bounded read from the client, one write upstream. */
    while (!rc && r->body_mode != B_NONE && !r->body_done) {
        struct iovec v[3];
        char size[24];
        long n = body_read(r, w->io, IO_BUF);
        int cnt = 1;
        if (n < 0) rc = (int)n;
        if (n <= 0) break;
        v[0].iov_base = w->io;
        v[0].iov_len = (size_t)n;
        if (r->body_mode == B_CHUNKED) {
            int k = snprintf(size, sizeof size, "%lx\r\n", (unsigned long)n);
            v[0].iov_base = size;
            v[0].iov_len = (size_t)k;
            v[1].iov_base = w->io;
            v[1].iov_len = (size_t)n;
            v[2].iov_base = (void *)(uintptr_t)"\r\n";
            v[2].iov_len = 2;
            cnt = 3;
        }
        rc = up_writev(r, v, cnt, idle_ms, 1);
    }
    if (!rc && r->body_mode == B_CHUNKED) {
        struct iovec v;
        v.iov_base = (void *)(uintptr_t)"0\r\n\r\n";
        v.iov_len = 5;
        rc = up_writev(r, &v, 1, idle_ms, 1);
    }
    if (rc == 1) {
        early = 1; /* answered before the whole body was sent */
        rc = 0;
    }
    if (rc) {
        up_close(r);
        return rc;
    }

    /* The response head; interim 1xx responses are dropped. */
    deadline = now_ms() + head_ms;
    for (;;) {
        ssize_t n;
        hl = head_end(w->up, ulen, &scanned);
        if (hl) {
            if (up_parse(w, w->up, hl, &u) < 0 || u.status < 100 || u.status == 101 ||
                u.status > 599) {
                up_close(r);
                return OK_FRONT_E_UPSTREAM;
            }
            if (u.status >= 200) break;
            memmove(w->up, w->up + hl, ulen - hl);
            ulen -= hl;
            scanned = 0;
            continue;
        }
        if (ulen == OK_FRONT_MAX_UPSTREAM_HEAD) {
            up_close(r);
            return OK_FRONT_E_UPSTREAM;
        }
        rc = relay_wait(r, deadline);
        if (rc <= 0) {
            up_close(r);
            return rc ? rc : OK_FRONT_E_UPSTREAM_TIMEOUT;
        }
        n = recv(r->c->up_fd, w->up + ulen, OK_FRONT_MAX_UPSTREAM_HEAD - ulen, 0);
        if (n > 0) {
            ulen += (size_t)n;
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            up_close(r);
            return OK_FRONT_E_UPSTREAM;
        }
    }

    uhl = hl;
    nobody = s->head_only || no_body_status(u.status);
    left = u.length;
    if (nobody) {
        umode = U_NONE;
        s->mode = R_NONE;
        send_len = u.has_len && u.status != 204; /* what a GET would have carried */
    } else if (u.chunked || !u.has_len) {
        umode = u.chunked ? U_CHUNKED : U_EOF;
        s->mode = r->minor >= 1 ? R_CHUNKED : R_UNTIL_CLOSE;
        if (s->mode == R_UNTIL_CLOSE) s->force_close = 1;
        send_len = 0;
    } else {
        umode = left ? U_LENGTH : U_NONE;
        s->mode = R_FIXED;
        send_len = 1;
    }
    if (early) s->force_close = 1;
    res_decide_close(s);
    hl = relay_head(r, s, up, &u, send_len, left, &rc);
    if (!hl) {
        s->mode = R_NONE;
        s->close = 0;
        up_close(r);
        return rc;
    }
    s->started = 1;
    s->status = u.status;
    rc = cl_write(s, w->head, hl);

    /* The response body: every upstream read goes to the client at once, and
     * the upstream is not read again until the client has taken it. */
    data = w->up + uhl; /* body bytes that arrived with the head */
    have = ulen - uhl;
    memset(&dec, 0, sizeof dec);
    while (!rc && umode != U_NONE) {
        ssize_t n;
        if (have) {
            if (umode == U_LENGTH) {
                if (have > left) have = (size_t)left;
                rc = res_body_write(s, data, have);
                left -= have;
                if (!left) umode = U_NONE;
            } else if (umode == U_EOF) {
                rc = res_body_write(s, data, have);
            } else {
                size_t used, made;
                int d = chunked_feed(&dec, data, have, &used, data, have, &made);
                if (d < 0) rc = s->failed = OK_FRONT_E_UPSTREAM;
                else if (made) rc = res_body_write(s, data, made);
                if (d == 1) umode = U_NONE;
            }
            have = 0;
            continue;
        }
        rc = relay_wait(r, now_ms() + idle_ms);
        if (rc <= 0) {
            rc = s->failed = rc ? rc : OK_FRONT_E_UPSTREAM_TIMEOUT;
            break;
        }
        rc = 0;
        n = recv(r->c->up_fd, w->io, IO_BUF, 0);
        if (n > 0) {
            data = w->io;
            have = (size_t)n;
        } else if (n == 0 && umode == U_EOF) {
            umode = U_NONE; /* a close-delimited body ends here */
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            rc = s->failed = OK_FRONT_E_UPSTREAM; /* cut short: the client must see it */
        }
    }
    up_close(r);
    return rc ? rc : res_end(s);
}

/* ---- serving one request (worker) ---------------------------------------------- */

/* HTTP status for a handler result when no response was started; 0: none. */
static int result_status(int rc)
{
    if (rc >= 400 && rc <= 599) return rc;
    switch (rc) {
    case OK_FRONT_E_TOO_LARGE: return 413;
    case OK_FRONT_E_BAD: return 400;
    case OK_FRONT_E_TIMEOUT: return 408;
    case OK_FRONT_E_CLOSED: return 0;
    case OK_FRONT_E_UPSTREAM_CONNECT:
    case OK_FRONT_E_UPSTREAM: return 502;
    case OK_FRONT_E_UPSTREAM_TIMEOUT: return 504;
    case OK_FRONT_E_NOT_FOUND: return 404;
    default: return 500;
    }
}

static int serve(worker *w, conn *c)
{
    ok_front *f = w->f;
    ok_front_req r;
    ok_front_res s;
    size_t left;
    int st, rc;

    memset(&r, 0, sizeof r);
    memset(&s, 0, sizeof s);
    r.f = f;
    r.c = c;
    r.w = w;
    r.res = &s;
    r.query = "";
    r.rpos = c->head_len;
    s.req = &r;
    w->ipos = w->ilen = 0;

    st = parse_head(&r, c->buf, c->head_len);
    if (r.method && !strcmp(r.method, "HEAD")) s.head_only = 1;
    if (st) {
        s.force_close = 1; /* what follows a refused head cannot be trusted */
        if (st == 405) ok_front_res_header(&s, "Allow", "GET, HEAD, POST, PUT, PATCH, DELETE, OPTIONS");
        ok_front_res_error(&s, st);
        return s.done ? V_CLOSE : V_ABORT;
    }
    rc = f->cfg.handler(&r, &s, f->cfg.user);
    if (!s.started) {
        st = result_status(rc);
        if (!st || s.failed) return V_ABORT;
        if (rc < 0 && rc != OK_FRONT_E_NOT_FOUND) s.force_close = 1;
        ok_front_res_error(&s, st);
    } else if (s.mode == R_CHUNKED || s.mode == R_UNTIL_CLOSE) {
        res_end(&s);
    }
    if (!s.done || s.failed) return V_ABORT; /* incomplete: the client must notice */
    if (s.close) return V_CLOSE;

    /* Keep-alive: read off a short unread body, keep pipelined read-ahead. */
    if (r.body_mode != B_NONE && !r.body_done) {
        r.read_deadline = now_ms() + DRAIN_MS;
        while (!r.body_done && body_read(&r, w->io, IO_BUF) > 0) {}
        if (!r.body_done) return V_CLOSE;
    }
    if (r.rpos < c->len) {
        left = c->len - r.rpos;
        memmove(c->buf, c->buf + r.rpos, left);
    } else {
        left = w->ilen - w->ipos;
        memcpy(c->buf, w->ibuf + w->ipos, left);
    }
    c->len = left;
    return V_KEEP;
}

static void *worker_main(void *arg)
{
    worker *w = arg;
    ok_front *f = w->f;
    for (;;) {
        conn *c;
        pthread_mutex_lock(&f->mu);
        while (!f->q_head && !f->quit) pthread_cond_wait(&f->cv, &f->mu);
        c = f->q_head;
        if (!c) {
            pthread_mutex_unlock(&f->mu);
            return NULL;
        }
        f->q_head = c->next;
        if (!f->q_head) f->q_tail = NULL;
        f->q_len--;
        f->busy++;
        c->next = NULL;
        c->active = 1;
        pthread_mutex_unlock(&f->mu);

        c->verdict = serve(w, c);
        c->served++;

        pthread_mutex_lock(&f->mu);
        c->active = 0;
        f->busy--;
        c->next = f->ret_head;
        f->ret_head = c;
        pthread_mutex_unlock(&f->mu);
        pipe_poke(f->wake_pipe[1]);
    }
}

/* ---- connections (loop thread) --------------------------------------------------- */

static void conn_close(ok_front *f, conn *c)
{
    close(c->fd);
    free(c->buf);
    f->conns[c->slot] = NULL;
    f->nconns--;
    free(c);
}

/* Half-close and wait briefly for the peer's FIN, discarding input, so the
 * final response is not destroyed by a reset. */
static void conn_linger(conn *c, long long now)
{
    shutdown(c->fd, SHUT_WR);
    c->state = C_LINGER;
    c->lingered = 0;
    c->deadline = now + LINGER_MS;
}

/* A short error from the loop itself (no worker involved), then linger. */
static void conn_quick(conn *c, int status, long long now)
{
    char buf[512], date[96];
    const char *rs = reason_of(status);
    int n;
    if (!rs) rs = "Status";
    http_date(date, sizeof date, time(NULL));
    n = snprintf(buf, sizeof buf,
                 "HTTP/1.1 %d %s\r\nDate: %s\r\nContent-Type: text/plain; charset=utf-8\r\n"
                 "Content-Length: %d\r\nX-Content-Type-Options: nosniff\r\n%s"
                 "Connection: close\r\n\r\n%d %s\n",
                 status, rs, date, (int)strlen(rs) + 5, status == 503 ? "Retry-After: 1\r\n" : "",
                 status, rs);
    if (n > 0 && (size_t)n < sizeof buf) {
        ssize_t k = send(c->fd, buf, (size_t)n, SEND_FLAGS); /* best effort: fits a fresh socket */
        (void)k;
    }
    conn_linger(c, now);
}

/* A complete head: queue it for a worker, or 503 when too many are waiting. */
static void conn_ready(ok_front *f, conn *c, long long now)
{
    int full;
    pthread_mutex_lock(&f->mu);
    full = f->q_len >= f->cfg.queue + (f->nthreads - f->busy);
    if (!full) {
        c->state = C_QUEUED;
        c->next = NULL;
        if (f->q_tail) f->q_tail->next = c;
        else f->q_head = c;
        f->q_tail = c;
        f->q_len++;
        pthread_cond_signal(&f->cv);
    }
    pthread_mutex_unlock(&f->mu);
    if (full) conn_quick(c, 503, now);
}

/* Looks for a complete head in c->buf after input arrived or a kept
 * connection came back with read-ahead. */
static void conn_scan(ok_front *f, conn *c, long long now)
{
    size_t hl;
    if (!c->scanned) { /* empty lines before a request line are ignored */
        size_t skip = 0;
        while (c->len - skip >= 2 && c->buf[skip] == '\r' && c->buf[skip + 1] == '\n') skip += 2;
        if (skip) {
            c->len -= skip;
            memmove(c->buf, c->buf + skip, c->len);
        }
    }
    if (!c->len) return;
    if (c->state == C_IDLE) {
        c->state = C_HEAD;
        c->deadline = now + f->cfg.head_timeout_ms;
    }
    hl = head_end(c->buf, c->len, &c->scanned);
    if (hl) {
        c->head_len = hl;
        conn_ready(f, c, now);
    } else if (c->len == f->cfg.max_head) {
        conn_quick(c, 431, now);
    }
}

static void conn_input(ok_front *f, conn *c, long long now)
{
    ssize_t n;
    if (c->state == C_LINGER) {
        char tmp[16384];
        n = recv(c->fd, tmp, sizeof tmp, 0);
        if (n > 0) {
            c->lingered += (size_t)n;
            if (c->lingered > LINGER_MAX) conn_close(f, c);
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            conn_close(f, c);
        }
        return;
    }
    if (!c->buf && !(c->buf = malloc(f->cfg.max_head))) {
        conn_close(f, c);
        return;
    }
    n = recv(c->fd, c->buf + c->len, f->cfg.max_head - c->len, 0);
    if (n > 0) {
        c->len += (size_t)n;
        conn_scan(f, c, now);
    } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        conn_close(f, c);
    }
}

static void accept_some(ok_front *f, long long now)
{
    int k;
    for (k = 0; k < ACCEPT_BURST; k++) {
        struct sockaddr_in sa;
        socklen_t sl = sizeof sa;
        conn *c;
        size_t i;
        int fd;
#if defined(__linux__) && defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK)
        fd = accept4(f->lfd, (struct sockaddr *)&sa, &sl, SOCK_CLOEXEC | SOCK_NONBLOCK);
#else
        fd = accept(f->lfd, (struct sockaddr *)&sa, &sl);
        if (fd >= 0 && fd_setup(fd) < 0) {
            close(fd);
            continue;
        }
#endif
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM)
                f->accept_pause = now + 100; /* do not spin on a readable listener */
            return;
        }
        if (sock_setup(fd) < 0) {
            close(fd);
            continue;
        }
        if (f->nconns >= f->cfg.max_conns) { /* make room: the longest-idle connection goes */
            conn *victim = NULL;
            for (i = 0; i < f->cfg.max_conns; i++) {
                c = f->conns[i];
                if (c && c->state == C_IDLE && (!victim || c->deadline < victim->deadline)) victim = c;
            }
            if (victim) conn_close(f, victim);
        }
        if (f->nconns >= f->cfg.max_conns || !(c = calloc(1, sizeof *c))) {
            close(fd);
            continue;
        }
        for (i = 0; f->conns[i]; i++) {}
        c->fd = fd;
        c->up_fd = -1;
        c->slot = i;
        c->state = C_IDLE;
        c->deadline = now + f->cfg.idle_timeout_ms;
        /* The TCP peer from accept(2); never a header. */
        if (sl < sizeof sa || sa.sin_family != AF_INET ||
            !inet_ntop(AF_INET, &sa.sin_addr, c->peer, sizeof c->peer))
            c->peer[0] = '\0';
        f->conns[i] = c;
        f->nconns++;
    }
}

/* Connections the workers are done with. */
static void take_returned(ok_front *f, long long now, int stopping)
{
    conn *list, *c;
    pthread_mutex_lock(&f->mu);
    list = f->ret_head;
    f->ret_head = NULL;
    pthread_mutex_unlock(&f->mu);
    while ((c = list) != NULL) {
        list = c->next;
        c->next = NULL;
        if (c->verdict == V_ABORT) {
            conn_close(f, c);
        } else if (c->verdict == V_CLOSE || stopping) {
            /* also for a kept connection while stopping: closing it with a
             * pipelined request unread would reset the response just sent */
            conn_linger(c, now);
        } else {
            c->state = C_IDLE;
            c->scanned = c->head_len = 0;
            c->deadline = now + f->cfg.idle_timeout_ms;
            if (c->len) {
                conn_scan(f, c, now); /* a pipelined request may be complete already */
            } else {
                free(c->buf);
                c->buf = NULL;
            }
        }
    }
}

/* The drain time is over: fail the I/O of every request in flight, drop
 * what no worker has started and close everything the loop owns. */
static void hard_cancel(ok_front *f)
{
    conn *q, *c;
    size_t i;
    pthread_mutex_lock(&f->mu);
    f->cancel = 1;
    q = f->q_head;
    f->q_head = f->q_tail = NULL;
    f->q_len = 0;
    for (i = 0; i < f->cfg.max_conns; i++) {
        c = f->conns[i];
        if (c && c->active) {
            shutdown(c->fd, SHUT_RDWR);
            if (c->up_fd >= 0) shutdown(c->up_fd, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&f->mu);
    while ((c = q) != NULL) {
        q = c->next;
        conn_close(f, c);
    }
    for (i = 0; i < f->cfg.max_conns; i++) {
        c = f->conns[i];
        if (c && c->state != C_QUEUED) conn_close(f, c);
    }
}

/* ---- lifecycle ----------------------------------------------------------------------- */

static void worker_free(worker *w)
{
    free(w->ibuf);
    free(w->io);
    free(w->hbuf);
    free(w->head);
    free(w->up);
    free(w->tpath);
    free(w->uh);
    memset(w, 0, sizeof *w);
}

static int worker_init(ok_front *f, worker *w)
{
    w->f = f;
    w->ibuf = malloc(f->cfg.max_head);
    w->io = malloc(IO_BUF);
    w->hbuf = malloc(OK_FRONT_MAX_RES_HEADER_BYTES);
    w->head = malloc(HEAD_BUF);
    w->up = malloc(OK_FRONT_MAX_UPSTREAM_HEAD);
    w->tpath = malloc(f->cfg.max_target + 1);
    w->uh = malloc(UP_MAX_HEADERS * sizeof *w->uh);
    if (w->ibuf && w->io && w->hbuf && w->head && w->up && w->tpath && w->uh) return 0;
    worker_free(w);
    return -1;
}

static void stop_workers(ok_front *f)
{
    unsigned i;
    pthread_mutex_lock(&f->mu);
    f->quit = 1;
    pthread_cond_broadcast(&f->cv);
    pthread_mutex_unlock(&f->mu);
    for (i = 0; i < f->nthreads; i++) {
        pthread_join(f->threads[i], NULL);
        worker_free(&f->workers[i]);
    }
    f->nthreads = 0;
}

static int start_workers(ok_front *f)
{
    pthread_attr_t attr;
    sigset_t block, old;
    unsigned i;
    int err = 0;
    /* The same stack on every libc (defaults range from 128 KiB to 8 MiB). */
    if (pthread_attr_init(&attr) != 0) return ENOMEM;
    if (pthread_attr_setstacksize(&attr, WORKER_STACK) != 0) {
        pthread_attr_destroy(&attr);
        return EINVAL;
    }
    /* Workers leave process signals to the application's threads. */
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGHUP);
    sigaddset(&block, SIGQUIT);
    sigaddset(&block, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &block, &old) != 0) {
        pthread_attr_destroy(&attr);
        return EINVAL;
    }
    for (i = 0; i < f->cfg.workers && !err; i++) {
        if (worker_init(f, &f->workers[i]) < 0) {
            err = ENOMEM;
        } else if ((err = pthread_create(&f->threads[i], &attr, worker_main, &f->workers[i])) != 0) {
            worker_free(&f->workers[i]);
        } else {
            f->nthreads++;
        }
    }
    (void)pthread_sigmask(SIG_SETMASK, &old, NULL);
    pthread_attr_destroy(&attr);
    if (err) stop_workers(f);
    return err;
}

int ok_front_run(ok_front *f)
{
    struct pollfd *pfds;
    conn **pmap;
    long long drain_at = 0;
    int stopping = 0, hard = 0, err;

    if (!f || f->ran) {
        errno = EINVAL;
        return -1;
    }
    f->ran = 1;
    pfds = malloc((f->cfg.max_conns + 3) * sizeof *pfds);
    pmap = malloc((f->cfg.max_conns + 3) * sizeof *pmap);
    err = pfds && pmap ? start_workers(f) : ENOMEM;
    if (err) {
        free(pfds);
        free(pmap);
        errno = err;
        return -1;
    }

    for (;;) {
        long long now = now_ms(), next = -1;
        nfds_t n = 0, k, first;
        int i_stop = -1, i_listen = -1, rc, timeout;
        size_t i;

        take_returned(f, now, stopping);
        for (i = 0; i < f->cfg.max_conns; i++) {
            conn *c = f->conns[i];
            if (!c || c->state == C_QUEUED || now < c->deadline) continue;
            if (c->state == C_HEAD) conn_quick(c, 408, now);
            else conn_close(f, c); /* idle or lingering long enough */
        }
        if (stopping && !hard && now >= drain_at) {
            hard = 1;
            hard_cancel(f);
        }
        if (stopping && !f->nconns) break;

        pfds[n].fd = f->wake_pipe[0];
        pfds[n].events = POLLIN;
        pfds[n++].revents = 0;
        if (!stopping) {
            i_stop = (int)n;
            pfds[n].fd = f->stop_pipe[0];
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
            if (now >= f->accept_pause) {
                i_listen = (int)n;
                pfds[n].fd = f->lfd;
                pfds[n].events = POLLIN;
                pfds[n++].revents = 0;
            } else {
                next = f->accept_pause;
            }
        } else if (!hard) {
            next = drain_at;
        }
        first = n;
        for (i = 0; i < f->cfg.max_conns; i++) {
            conn *c = f->conns[i];
            if (!c || c->state == C_QUEUED) continue;
            pfds[n].fd = c->fd;
            pfds[n].events = POLLIN;
            pfds[n].revents = 0;
            pmap[n++] = c;
            if (next < 0 || c->deadline < next) next = c->deadline;
        }
        timeout = next < 0 ? -1 : next <= now ? 0 : next - now > INT_MAX ? INT_MAX : (int)(next - now);
        rc = poll(pfds, n, timeout);
        if (rc < 0) {
            if (errno == EINTR) continue;
            err = errno; /* cannot wait any more: shut down at once */
            hard_cancel(f);
            for (;;) {
                take_returned(f, now_ms(), 1);
                for (i = 0; i < f->cfg.max_conns; i++) /* nothing may linger: it could not be waited for */
                    if (f->conns[i] && f->conns[i]->state != C_QUEUED) conn_close(f, f->conns[i]);
                if (!f->nconns) break;
                poll(NULL, 0, 10);
            }
            break;
        }
        now = now_ms();
        if (pfds[0].revents) pipe_drain(f->wake_pipe[0]);
        for (k = first; k < n; k++) /* before anything below closes other connections */
            if (pfds[k].revents) conn_input(f, pmap[k], now);
        if (i_stop >= 0 && pfds[i_stop].revents) {
            pipe_drain(f->stop_pipe[0]);
            stopping = 1;
            pthread_mutex_lock(&f->mu);
            f->stopping = 1;
            pthread_mutex_unlock(&f->mu);
            close(f->lfd); /* new connections are refused from now on */
            f->lfd = -1;
            drain_at = now + f->cfg.drain_ms;
            for (i = 0; i < f->cfg.max_conns; i++)
                if (f->conns[i] && f->conns[i]->state == C_IDLE) conn_close(f, f->conns[i]);
        } else if (i_listen >= 0 && pfds[i_listen].revents) {
            accept_some(f, now);
        }
    }
    stop_workers(f);
    free(pfds);
    free(pmap);
    if (err) {
        errno = err;
        return -1;
    }
    return 0;
}

void ok_front_stop(ok_front *f)
{
    if (f) pipe_poke(f->stop_pipe[1]);
}

static void on_signal(int sig)
{
    int fd = (int)g_sig_fd;
    (void)sig;
    if (fd >= 0) pipe_poke(fd);
}

int ok_front_stop_on_signals(ok_front *f)
{
    struct sigaction sa;
    if (!f) {
        errno = EINVAL;
        return -1;
    }
    if (g_sig_front) {
        if (g_sig_front == f) return 0;
        errno = EBUSY;
        return -1;
    }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigfillset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    g_sig_fd = f->stop_pipe[1];
    if (sigaction(SIGINT, &sa, &f->old_int) < 0) {
        g_sig_fd = -1;
        return -1;
    }
    if (sigaction(SIGTERM, &sa, &f->old_term) < 0) {
        sigaction(SIGINT, &f->old_int, NULL);
        g_sig_fd = -1;
        return -1;
    }
    g_sig_front = f;
    f->sig_installed = 1;
    return 0;
}

uint16_t ok_front_port(const ok_front *f) { return f ? f->port : 0; }

static int pipe_open(int p[2])
{
    if (pipe(p) < 0) return -1;
    if (fd_setup(p[0]) < 0 || fd_setup(p[1]) < 0) {
        close(p[0]);
        close(p[1]);
        p[0] = p[1] = -1;
        return -1;
    }
    return 0;
}

/* Applies a default to a 0 field and checks the cap. */
static int cfg_uint(unsigned *v, unsigned dflt, unsigned max)
{
    if (!*v) *v = dflt;
    return *v <= max;
}

ok_front *ok_front_open(const ok_front_config *cfg)
{
    ok_front *f;
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    int one = 1, err;

    if (!cfg || !cfg->handler) {
        errno = EINVAL;
        return NULL;
    }
    f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->cfg = *cfg;
    f->lfd = f->stop_pipe[0] = f->stop_pipe[1] = f->wake_pipe[0] = f->wake_pipe[1] = -1;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(cfg->port);
    if (!f->cfg.max_head) f->cfg.max_head = OK_FRONT_DEFAULT_MAX_HEAD;
    if (!f->cfg.max_target)
        f->cfg.max_target = f->cfg.max_head < OK_FRONT_DEFAULT_MAX_TARGET ? f->cfg.max_head
                                                                          : OK_FRONT_DEFAULT_MAX_TARGET;
    if (!f->cfg.max_body) f->cfg.max_body = OK_FRONT_DEFAULT_MAX_BODY;
    if (!cfg_uint(&f->cfg.workers, OK_FRONT_DEFAULT_WORKERS, 256) ||
        !cfg_uint(&f->cfg.max_conns, OK_FRONT_DEFAULT_MAX_CONNS, 4096) ||
        !cfg_uint(&f->cfg.queue, OK_FRONT_DEFAULT_QUEUE, 4096) ||
        !cfg_uint(&f->cfg.head_timeout_ms, OK_FRONT_DEFAULT_HEAD_TIMEOUT_MS, MAX_TIMEOUT_MS) ||
        !cfg_uint(&f->cfg.idle_timeout_ms, OK_FRONT_DEFAULT_IDLE_TIMEOUT_MS, MAX_TIMEOUT_MS) ||
        !cfg_uint(&f->cfg.io_timeout_ms, OK_FRONT_DEFAULT_IO_TIMEOUT_MS, MAX_TIMEOUT_MS) ||
        !cfg_uint(&f->cfg.drain_ms, OK_FRONT_DEFAULT_DRAIN_MS, MAX_TIMEOUT_MS) ||
        !cfg_uint(&f->cfg.keepalive_requests, OK_FRONT_DEFAULT_KEEPALIVE_REQUESTS, UINT_MAX) ||
        f->cfg.max_head < 1024 || f->cfg.max_head > 65536 || f->cfg.max_target > f->cfg.max_head ||
        f->cfg.max_body > (uint64_t)INT64_MAX ||
        inet_pton(AF_INET, cfg->bind_ipv4 ? cfg->bind_ipv4 : "127.0.0.1", &sa.sin_addr) != 1) {
        free(f);
        errno = EINVAL;
        return NULL;
    }
    if (pthread_mutex_init(&f->mu, NULL) != 0) {
        free(f);
        errno = ENOMEM;
        return NULL;
    }
    if (pthread_cond_init(&f->cv, NULL) != 0) {
        pthread_mutex_destroy(&f->mu);
        free(f);
        errno = ENOMEM;
        return NULL;
    }
    f->conns = calloc(f->cfg.max_conns + 1, sizeof *f->conns); /* + a NULL sentinel */
    f->threads = calloc(f->cfg.workers, sizeof *f->threads);
    f->workers = calloc(f->cfg.workers, sizeof *f->workers);
    if (!f->conns || !f->threads || !f->workers) {
        errno = ENOMEM;
        goto fail;
    }
    if (pipe_open(f->stop_pipe) < 0 || pipe_open(f->wake_pipe) < 0) goto fail;
    f->lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (f->lfd < 0 || fd_setup(f->lfd) < 0 ||
        setsockopt(f->lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) < 0 ||
        bind(f->lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(f->lfd, SOMAXCONN) < 0 ||
        getsockname(f->lfd, (struct sockaddr *)&sa, &sl) < 0)
        goto fail;
    f->port = ntohs(sa.sin_port);
    return f;
fail:
    err = errno;
    ok_front_free(f);
    errno = err;
    return NULL;
}

void ok_front_free(ok_front *f)
{
    size_t i;
    if (!f) return;
    if (f->sig_installed) {
        sigaction(SIGINT, &f->old_int, NULL);
        sigaction(SIGTERM, &f->old_term, NULL);
        g_sig_fd = -1;
        g_sig_front = NULL;
    }
    if (f->nthreads) stop_workers(f);
    for (i = 0; f->conns && i < f->cfg.max_conns; i++)
        if (f->conns[i]) conn_close(f, f->conns[i]);
    if (f->lfd >= 0) close(f->lfd);
    for (i = 0; i < 2; i++) {
        if (f->stop_pipe[i] >= 0) close(f->stop_pipe[i]);
        if (f->wake_pipe[i] >= 0) close(f->wake_pipe[i]);
    }
    free(f->conns);
    free(f->threads);
    free(f->workers);
    pthread_cond_destroy(&f->cv);
    pthread_mutex_destroy(&f->mu);
    free(f);
}
