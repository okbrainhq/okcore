/* OkCore transport: opt-in write methods with spooled request bodies
 * (Content-Length and chunked framing, limits, truncation, slow clients,
 * Origin/Sec-Fetch-Site guards), ok_res_file downloads with single ranges,
 * ok_res_sse event streams (concurrency, backpressure, cancellation, idle
 * CPU, stream cap, stop) and ok_res_empty. White-box parser/setter checks
 * first, then raw HTTP over 127.0.0.1 against in-process servers (inline and
 * with workers), so ASan/LSan and TSan see everything. File descriptors and
 * spool files are counted before and after. Linux (uses /proc/self/fd).
 * Prints "ok N - name"; exit status 0 iff all pass. Fault injection (spool
 * unlink failure, a stalled send) interposes a few libc calls on Linux. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* RTLD_NEXT, O_TMPFILE for the fault-injection wrappers */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* RTLD_NEXT, INADDR_LOOPBACK, mkdtemp, MSG_NOSIGNAL */
#endif
#include <ok/ok.h>

#include "../src/ok_internal.h" /* white-box: ok__parse_request_ex, struct ok_response */

#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/sendfile.h>
#endif
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static int g_run, g_fail;
static pthread_mutex_t g_check_mu = PTHREAD_MUTEX_INITIALIZER;

#define CHECK(name, cond)                                                      \
    do {                                                                       \
        int ok_ = (cond);                                                      \
        pthread_mutex_lock(&g_check_mu);                                       \
        g_run++;                                                               \
        if (!ok_) g_fail++;                                                    \
        printf("%s %d - %s\n", ok_ ? "ok" : "not ok", g_run, (name));          \
        if (!ok_) printf("#   at %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        fflush(stdout);                                                        \
        pthread_mutex_unlock(&g_check_mu);                                     \
    } while (0)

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

/* ------------------------------------------------------------ fault injection */

/* The test binary's definitions win over libc's for the statically linked
 * library; each forwards to the next definition (libc or a sanitizer). All
 * hooks are off unless a test arms them. */
static char g_spool[96];        /* the upload spool dir ($TMPDIR) */
static atomic_int g_fi_spool;   /* O_TMPFILE in g_spool fails, unlink in it fails */
static atomic_int g_fi_slow;    /* next full send from the server thread stalls */
static atomic_int g_fi_slept;   /* that stall is over */
static atomic_int g_fi_late;    /* preads by the server thread after the stall */
static atomic_int g_fi_write_err; /* errno for failing server spool write (ENOSPC/EFBIG) */
static atomic_size_t g_fi_write_allow; /* bytes allowed before failing server spool write */
static atomic_int g_fi_sendfile_err; /* errno to fail server sendfile with (EINVAL/ENOSYS/EOPNOTSUPP) */
static atomic_int g_fi_sendfile_partial_pipe; /* simulate partial sendfile + queued SIGPIPE */
static atomic_int g_fi_sendfile_calls; /* server sendfile calls observed */
static atomic_int g_fi_nodelay_calls;  /* server TCP_NODELAY setsockopt calls observed */
static _Thread_local int t_server; /* this thread runs ok_app_run */
static int (*real_open)(const char *, int, ...);
static int (*real_unlink)(const char *);
static ssize_t (*real_send)(int, const void *, size_t, int);
static ssize_t (*real_pread)(int, void *, size_t, off_t);
static ssize_t (*real_write)(int, const void *, size_t);
static int (*real_setsockopt)(int, int, int, const void *, socklen_t);
#if defined(__linux__)
static ssize_t (*real_sendfile)(int, int, off_t *, size_t);
#endif

/* dlsym through a void * object (POSIX), so -Wpedantic stays quiet. */
static void next_sym(void *fp, const char *name)
{
    void *f = dlsym(RTLD_NEXT, name);
    if (!f) abort();
    memcpy(fp, &f, sizeof f);
}

/* Called first in main, before any thread exists. */
static void fi_init(void)
{
    next_sym(&real_open, "open");
    next_sym(&real_unlink, "unlink");
    next_sym(&real_send, "send");
    next_sym(&real_pread, "pread");
    next_sym(&real_write, "write");
    next_sym(&real_setsockopt, "setsockopt");
#if defined(__linux__)
    next_sym(&real_sendfile, "sendfile");
#endif
}

static int in_spool(const char *path)
{
    size_t n = strlen(g_spool);
    return n && strncmp(path, g_spool, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

int open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if ((flags & O_CREAT)
#ifdef O_TMPFILE
        || (flags & O_TMPFILE) == O_TMPFILE
#endif
    ) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
#ifdef O_TMPFILE
    if (atomic_load(&g_fi_spool) && (flags & O_TMPFILE) == O_TMPFILE && in_spool(path)) {
        errno = EOPNOTSUPP; /* as on a file system without O_TMPFILE: mkstemp path */
        return -1;
    }
#endif
    if (!real_open) fi_init();
    return real_open(path, flags, mode);
}

int unlink(const char *path)
{
    if (atomic_load(&g_fi_spool) && in_spool(path)) {
        errno = EPERM;
        return -1;
    }
    if (!real_unlink) fi_init();
    return real_unlink(path);
}

ssize_t send(int fd, const void *p, size_t n, int flags)
{
    ssize_t r;
    if (!real_send) fi_init();
    r = real_send(fd, p, n, flags);
    if (t_server && r > 0 && (size_t)r == n && atomic_exchange(&g_fi_slow, 0)) {
        msleep(1300); /* past the 1 s stop drain */
        atomic_store(&g_fi_slept, 1);
    }
    return r;
}

ssize_t pread(int fd, void *buf, size_t n, off_t off)
{
    if (t_server && atomic_load(&g_fi_slept)) atomic_fetch_add(&g_fi_late, 1);
    if (!real_pread) fi_init();
    return real_pread(fd, buf, n, off);
}

int setsockopt(int sockfd, int level, int optname, const void *optval, socklen_t optlen)
{
    if (!real_setsockopt) fi_init();
#ifdef TCP_NODELAY
    if (t_server && level == IPPROTO_TCP && optname == TCP_NODELAY && optval && optlen >= (socklen_t)sizeof(int) &&
        *(const int *)optval != 0)
        atomic_fetch_add(&g_fi_nodelay_calls, 1);
#endif
    return real_setsockopt(sockfd, level, optname, optval, optlen);
}

#if defined(__linux__)
ssize_t sendfile(int out_fd, int in_fd, off_t *offset, size_t count)
{
    ssize_t r;
    int err;
    if (!real_sendfile) fi_init();
    if (t_server) {
        if (atomic_load(&g_fi_slept)) atomic_fetch_add(&g_fi_late, 1);
        atomic_fetch_add(&g_fi_sendfile_calls, 1);
        if ((err = atomic_load(&g_fi_sendfile_err)) != 0) {
            errno = err;
            return -1;
        }
        if (count > 4096 && atomic_exchange(&g_fi_sendfile_partial_pipe, 0)) {
            r = real_sendfile(out_fd, in_fd, offset, 4096);
            if (r > 0) (void)pthread_kill(pthread_self(), SIGPIPE);
            return r;
        }
    }
    r = real_sendfile(out_fd, in_fd, offset, count);
    if (t_server && r > 0 && atomic_exchange(&g_fi_slow, 0)) {
        msleep(1300); /* past the 1 s stop drain */
        atomic_store(&g_fi_slept, 1);
    }
    return r;
}
#endif

ssize_t write(int fd, const void *buf, size_t n)
{
    int err;
    if (!real_write) fi_init();
    if (t_server && (err = atomic_load(&g_fi_write_err)) != 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
            size_t allow = atomic_load(&g_fi_write_allow);
            if (allow == 0) {
                errno = err;
                return -1;
            }
            if (n > allow) {
                atomic_store(&g_fi_write_allow, 0);
                n = allow;
            } else {
                atomic_store(&g_fi_write_allow, allow - n);
            }
        }
    }
    return real_write(fd, buf, n);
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
    return n - 1; /* the DIR's own fd */
}

/* Wait (up to ms) for the fd count to drop back to `want`. */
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
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) n++;
    closedir(d);
    return n;
}

static unsigned long long fnv(const unsigned char *p, size_t n, unsigned long long h)
{
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ULL;
    return h;
}
#define FNV0 14695981039346656037ULL

/* Deterministic test data. */
#define MAIN_SIZE (3 * 1024 * 1024 + 5)
#define BIG_SIZE (16 * 1024 * 1024)
#define UP_BIG (3 * 1024 * 1024 + 17)
static unsigned char *g_data; /* BIG_SIZE pattern bytes */
static char g_dir[64], g_main_path[128], g_big_path[128], g_empty_path[128], g_sparse_path[128];

static void make_data(void)
{
    unsigned x = 2463534242u;
    g_data = malloc(BIG_SIZE);
    for (size_t i = 0; i < BIG_SIZE; i++) {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        g_data[i] = (unsigned char)x;
    }
}

static int write_file(const char *path, const unsigned char *p, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    while (fd >= 0 && n) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) break;
        p += w, n -= (size_t)w;
    }
    if (fd >= 0) close(fd);
    return fd >= 0 && n == 0 ? 0 : -1;
}

/* ------------------------------------------------------------ handlers */

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_calls; /* write_handler invocations */

static int calls(void)
{
    int n;
    pthread_mutex_lock(&g_mu);
    n = g_calls;
    pthread_mutex_unlock(&g_mu);
    return n;
}

/* Echo method, path, size and FNV-1a of the body, and verify the borrowed fd:
 * regular, at offset 0, exactly body_size bytes, rewindable. */
static int w_handler(const ok_request *req, ok_response *res, void *user)
{
    const char *path = ok_req_path(req);
    int fd = ok_req_body_fd(req), good = 1;
    size_t n = ok_req_body_size(req), got = 0;
    unsigned long long h = FNV0;
    char hex[24], tok[32];
    (void)user;
    pthread_mutex_lock(&g_mu);
    g_calls++;
    pthread_mutex_unlock(&g_mu);
    if (strcmp(path, "/deny") == 0 &&
        (ok_req_header(req, "X-Token", tok, sizeof tok) != OK_PARAM_OK || strcmp(tok, "secret") != 0))
        return ok_res_error(res, 401, "denied"); /* app-level access check */
    if (strcmp(path, "/empty") == 0) return ok_res_empty(res, 204);
    if (strcmp(path, "/created") == 0) return ok_res_empty(res, 201);
    if (fd >= 0) {
        struct stat st;
        unsigned char buf[65536], first[16];
        ssize_t r;
        size_t nfirst = 0;
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (size_t)st.st_size != n ||
            lseek(fd, 0, SEEK_CUR) != 0)
            good = 0;
        while ((r = read(fd, buf, sizeof buf)) > 0) {
            if (!got) memcpy(first, buf, nfirst = (size_t)r < sizeof first ? (size_t)r : sizeof first);
            h = fnv(buf, (size_t)r, h);
            got += (size_t)r;
        }
        if (got != n || lseek(fd, 0, SEEK_SET) != 0 || read(fd, buf, nfirst) != (ssize_t)nfirst ||
            memcmp(buf, first, nfirst) != 0)
            good = 0;
    } else if (n != 0) {
        good = 0;
    }
    snprintf(hex, sizeof hex, "%016llx", h);
    {
        ok_json_field f[] = { OK_JSON_STR("m", ok_req_method(req)), OK_JSON_STR("p", path),
                              OK_JSON_NUM("n", (long long)n), OK_JSON_STR("h", hex),
                              OK_JSON_BOOLEAN("fd", fd >= 0), OK_JSON_BOOLEAN("good", good) };
        return ok_res_json(res, 200, f, OK_COUNTOF(f));
    }
}

static int h_ping(const ok_request *req, ok_response *res, void *user)
{
    ok_json_field f[] = { OK_JSON_BOOLEAN("ok", 1) };
    (void)req, (void)user;
    return ok_res_json(res, 200, f, OK_COUNTOF(f));
}

/* /file?w=main|big|empty[&etag=1]: opens, moves its own offset to 7, hands
 * the fd to ok_res_file, checks the offset is untouched and closes it. */
static int h_file(const ok_request *req, ok_response *res, void *user)
{
    char w[16], e[4];
    const char *path = g_main_path;
    int fd, rc;
    (void)user;
    if (ok_req_param(req, "w", w, sizeof w, NULL) == OK_PARAM_OK)
        path = strcmp(w, "big") == 0 ? g_big_path : strcmp(w, "empty") == 0 ? g_empty_path : g_main_path;
    if ((fd = open(path, O_RDONLY)) < 0) return -1;
    lseek(fd, 7, SEEK_SET);
    rc = ok_res_file(res, req, fd, "application/octet-stream");
    if (rc == 0 && lseek(fd, 0, SEEK_CUR) != 7) rc = -1;
    close(fd);
    if (rc == 0 && ok_req_param(req, "etag", e, sizeof e, NULL) == OK_PARAM_OK) rc = ok_res_cache(res, "f1", 0);
    return rc;
}

/* /nap?ms=N: holds the (inline) poll thread for N ms. */
static int h_nap(const ok_request *req, ok_response *res, void *user)
{
    char v[16];
    (void)user;
    if (ok_req_param(req, "ms", v, sizeof v, NULL) == OK_PARAM_OK) msleep(atol(v));
    return h_ping(req, res, user);
}

/* ---- event-stream producers ---- */

enum { P_COUNT, P_FOREVER, P_FLOOD, P_WAIT };

typedef struct producer {
    pthread_t th;
    int used, wfd, mode, n, delay, epipe;
    long long epipe_at, started;
    size_t written, flood;
} producer;

#define MAX_PROD 160
static producer g_prod[MAX_PROD];
static int g_nprod, g_go;
static pthread_cond_t g_go_cv = PTHREAD_COND_INITIALIZER;

static size_t event(char *buf, size_t cap, int i)
{
    int n = snprintf(buf, cap, "id: %d\ndata: event %d of the stream\n\n", i, i);
    return (size_t)n;
}

static void expected_events(char *buf, size_t cap, int n)
{
    size_t len = 0;
    buf[0] = '\0';
    for (int i = 0; i < n && len < cap; i++) len += event(buf + len, cap - len, i);
}

/* epipe/epipe_at/flood/written are read by the test thread: under g_mu. */
static void saw_epipe(producer *p)
{
    pthread_mutex_lock(&g_mu);
    p->epipe = 1;
    p->epipe_at = now_ms();
    pthread_mutex_unlock(&g_mu);
}

static int pwrite_all(producer *p, const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(p->wfd, s, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EPIPE) saw_epipe(p);
            return -1;
        }
        s += w, n -= (size_t)w;
    }
    return 0;
}

static void *producer_main(void *arg)
{
    producer *p = arg;
    char ev[256];
    long long give_up = now_ms() + 15000; /* never hang the suite */
    if (p->mode == P_COUNT) {
        for (int i = 0; i < p->n; i++) {
            if (pwrite_all(p, ev, event(ev, sizeof ev, i)) != 0) break;
            if (p->delay) msleep(p->delay);
        }
    } else if (p->mode == P_FOREVER) {
        for (int i = 0; now_ms() < give_up; i++) {
            if (pwrite_all(p, ev, event(ev, sizeof ev, i)) != 0) break;
            msleep(p->delay ? p->delay : 10);
        }
    } else if (p->mode == P_FLOOD) {
        /* Non-blocking until the pipe is full: measures how much the host
         * accepts from a producer whose client does not read. Then wait for
         * the host to cut the stalled client (EPIPE). */
        char line[1024];
        size_t written = 0;
        memset(line, 'x', sizeof line);
        memcpy(line, "data: ", 6);
        line[1022] = '\n', line[1023] = '\n';
        fcntl(p->wfd, F_SETFL, fcntl(p->wfd, F_GETFL) | O_NONBLOCK);
        while (now_ms() < give_up) {
            ssize_t w = write(p->wfd, line, sizeof line);
            if (w > 0) {
                written += (size_t)w;
                pthread_mutex_lock(&g_mu);
                p->written = written;
                pthread_mutex_unlock(&g_mu);
                continue;
            }
            if (w < 0 && errno == EAGAIN) {
                struct pollfd q = { p->wfd, POLLOUT, 0 };
                pthread_mutex_lock(&g_mu);
                if (!p->flood) p->flood = written ? written : 1;
                pthread_mutex_unlock(&g_mu);
                poll(&q, 1, 50);
                continue;
            }
            if (w < 0 && errno == EPIPE) saw_epipe(p);
            break;
        }
    } else { /* P_WAIT: one event, wait for g_go, one more, close */
        if (pwrite_all(p, ev, event(ev, sizeof ev, 0)) == 0) {
            pthread_mutex_lock(&g_mu);
            while (!g_go) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_sec += 1;
                pthread_cond_timedwait(&g_go_cv, &g_mu, &ts);
                if (now_ms() > give_up) break;
            }
            pthread_mutex_unlock(&g_mu);
            pwrite_all(p, ev, event(ev, sizeof ev, 1));
        }
    }
    close(p->wfd);
    return NULL;
}

/* /sse?mode=count|forever|flood|wait&n=N&delay=MS */
static int h_sse(const ok_request *req, ok_response *res, void *user)
{
    char v[16];
    int fds[2], idx;
    producer *p;
    (void)user;
    pthread_mutex_lock(&g_mu);
    idx = g_nprod < MAX_PROD ? g_nprod++ : -1;
    pthread_mutex_unlock(&g_mu);
    if (idx < 0 || pipe(fds) != 0) return -1;
    p = &g_prod[idx];
    memset(p, 0, sizeof *p);
    p->wfd = fds[1];
    p->n = ok_req_param(req, "n", v, sizeof v, NULL) == OK_PARAM_OK ? atoi(v) : 3;
    p->delay = ok_req_param(req, "delay", v, sizeof v, NULL) == OK_PARAM_OK ? atoi(v) : 0;
    p->mode = P_COUNT;
    if (ok_req_param(req, "mode", v, sizeof v, NULL) == OK_PARAM_OK)
        p->mode = strcmp(v, "forever") == 0 ? P_FOREVER : strcmp(v, "flood") == 0 ? P_FLOOD
                : strcmp(v, "wait") == 0 ? P_WAIT : P_COUNT;
    p->started = now_ms();
    if (ok_res_sse(res, fds[0]) != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    close(fds[0]); /* the host holds its own duplicate */
    if (pthread_create(&p->th, NULL, producer_main, p) != 0) {
        close(fds[1]);
        return -1;
    }
    pthread_mutex_lock(&g_mu);
    p->used = 1;
    pthread_mutex_unlock(&g_mu);
    return 0;
}

static void join_producers(void)
{
    for (int i = 0; i < MAX_PROD; i++) {
        int used;
        pthread_mutex_lock(&g_mu);
        used = g_prod[i].used;
        g_prod[i].used = 0;
        pthread_mutex_unlock(&g_mu);
        if (used) pthread_join(g_prod[i].th, NULL);
    }
    pthread_mutex_lock(&g_mu);
    g_nprod = 0;
    g_go = 0;
    pthread_mutex_unlock(&g_mu);
}

/* /file-var?sz=N[&shrink=M]: unlinked temp file of N bytes from g_data,
 * optionally truncated to M bytes after ok_res_file to exercise shrink handling. */
static int h_file_var(const ok_request *req, ok_response *res, void *user)
{
    char v[32], path[160];
    size_t sz = 4096, left;
    long long shrink = -1;
    const unsigned char *p = g_data;
    int fd, rc;
    (void)user;
    if (ok_req_param(req, "sz", v, sizeof v, NULL) == OK_PARAM_OK) sz = (size_t)strtoull(v, NULL, 10);
    if (sz > BIG_SIZE) return ok_res_error(res, 400, "too big");
    if (ok_req_param(req, "shrink", v, sizeof v, NULL) == OK_PARAM_OK) shrink = strtoll(v, NULL, 10);
    snprintf(path, sizeof path, "%s/var-XXXXXX", g_dir);
    if ((fd = mkstemp(path)) < 0) return -1;
    unlink(path);
    left = sz;
    while (left) {
        ssize_t w = write(fd, p, left);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { close(fd); return -1; }
        p += w, left -= (size_t)w;
    }
    lseek(fd, 5, SEEK_SET);
    rc = ok_res_file(res, req, fd, "application/octet-stream");
    if (rc == 0 && lseek(fd, 0, SEEK_CUR) != 5) rc = -1;
    if (rc == 0 && shrink >= 0 && ftruncate(fd, (off_t)shrink) != 0) rc = -1;
    close(fd);
    return rc;
}

/* /file-sparse: serves the sparse >4 GiB test file without modifying caller offset. */
static int h_file_sparse(const ok_request *req, ok_response *res, void *user)
{
    int fd, rc;
    (void)user;
    if (!g_sparse_path[0] || (fd = open(g_sparse_path, O_RDONLY)) < 0) return -1;
    lseek(fd, 7, SEEK_SET);
    rc = ok_res_file(res, req, fd, "application/octet-stream");
    if (rc == 0 && lseek(fd, 0, SEEK_CUR) != 7) rc = -1;
    close(fd);
    return rc;
}

static const ok_route routes[] = { { "/ping", h_ping },
                                   { "/file", h_file },
                                   { "/file-var", h_file_var },
                                   { "/file-sparse", h_file_sparse },
                                   { "/sse", h_sse },
                                   { "/nap", h_nap } };

/* ------------------------------------------------------------ server */

typedef struct server {
    ok_app *app;
    pthread_t th;
    int rc;
    unsigned port;
    long long stopped_in; /* ms from ok_app_stop to ok_app_run returning */
} server;

static void *run_main(void *arg)
{
    server *s = arg;
    t_server = 1;
    s->rc = ok_app_run(s->app);
    return NULL;
}

static int srv_start(server *s, unsigned workers, int writes, size_t max_upload, unsigned timeout_ms,
                     unsigned max_clients)
{
    ok_config cfg;
    memset(s, 0, sizeof *s);
    memset(&cfg, 0, sizeof cfg);
    cfg.routes = routes;
    cfg.route_count = OK_COUNTOF(routes);
    cfg.workers = workers;
    cfg.timeout_ms = timeout_ms;
    cfg.max_clients = max_clients;
    if (writes) cfg.write_handler = w_handler;
    cfg.max_upload = max_upload;
    if (!(s->app = ok_app_open(&cfg))) return -1;
    s->port = ok_app_port(s->app);
    if (pthread_create(&s->th, NULL, run_main, s) != 0) {
        ok_app_free(s->app);
        return -1;
    }
    return 0;
}

static int srv_stop(server *s)
{
    long long t = now_ms();
    ok_app_stop(s->app);
    pthread_join(s->th, NULL);
    s->stopped_in = now_ms() - t;
    ok_app_free(s->app);
    return s->rc;
}

/* ------------------------------------------------------------ client */

static int lo_connect(unsigned port, int rcvbuf)
{
    struct sockaddr_in sa;
    struct timeval tv = { 10, 0 };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (rcvbuf) setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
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
    char *buf; /* whole reply, NUL-terminated */
    size_t len;
    char head[4096];
    const char *body;
    size_t body_len;
} hres;

static void parse_resp(hres *r)
{
    char *e;
    r->status = 0;
    r->head[0] = '\0';
    r->body = NULL;
    r->body_len = 0;
    if (!r->buf) return;
    if (sscanf(r->buf, "HTTP/1.1 %d", &r->status) != 1) r->status = 0;
    if ((e = strstr(r->buf, "\r\n\r\n")) != NULL && (size_t)(e + 4 - r->buf) < sizeof r->head) {
        memcpy(r->head, r->buf, (size_t)(e + 4 - r->buf));
        r->head[e + 4 - r->buf] = '\0';
        r->body = e + 4;
        r->body_len = r->len - (size_t)(r->body - r->buf);
    }
}

/* Read to EOF (or error/timeout) and parse. */
static void read_resp(int fd, hres *r)
{
    size_t cap = 1 << 16;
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
    parse_resp(r);
}

/* One request: head (method, target, extra header lines) + body bytes. */
static int fetch(unsigned port, const char *method, const char *target, const char *extra, const void *body,
                 size_t blen, hres *r)
{
    char head[4096];
    int fd = lo_connect(port, 0);
    memset(r, 0, sizeof *r);
    if (fd < 0) return -1;
    snprintf(head, sizeof head, "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n%s\r\n", method, target, port,
             extra ? extra : "");
    if (send_str(fd, head) == 0 && blen) send_all(fd, body, blen);
    read_resp(fd, r);
    close(fd);
    return 0;
}

static int has(const hres *r, const char *s) { return strstr(r->head, s) != NULL; }

static int body_is(const hres *r, const char *s)
{
    return r->body && r->body_len == strlen(s) && memcmp(r->body, s, r->body_len) == 0;
}

/* Expected JSON of w_handler for a body. */
static void echo_json(char *out, size_t cap, const char *m, const char *p, const unsigned char *b, size_t n)
{
    snprintf(out, cap, "{\"m\":\"%s\",\"p\":\"%s\",\"n\":%zu,\"h\":\"%016llx\",\"fd\":%s,\"good\":true}", m, p,
             n, fnv(b, n, FNV0), n ? "true" : "false");
}

static int echo_ok(const hres *r, const char *m, const char *p, const unsigned char *b, size_t n)
{
    char want[256];
    echo_json(want, sizeof want, m, p, b, n);
    return r->status == 200 && body_is(r, want);
}

/* Chunked encoding of data[0..n) with sizes cycling through `sizes`. */
static char *chunked(const unsigned char *data, size_t n, const size_t *sizes, size_t nsizes, size_t *out_len)
{
    size_t cap = 2 * n + 64, len = 0, k = 0, i = 0;
    char *b = malloc(cap + 64);
    while (b && i < n) {
        size_t c = sizes[k++ % nsizes], need;
        if (c > n - i) c = n - i;
        need = len + 32 + c;
        if (need > cap) {
            char *nb = realloc(b, (cap = need * 2) + 64);
            if (!nb) { free(b); return NULL; }
            b = nb;
        }
        len += (size_t)sprintf(b + len, k % 3 == 0 ? "%zX\r\n" : k % 3 == 1 ? "%zx\r\n" : "000%zx\r\n", c);
        memcpy(b + len, data + i, c);
        len += c;
        memcpy(b + len, "\r\n", 2);
        len += 2;
        i += c;
    }
    if (b) {
        memcpy(b + len, "0\r\n\r\n", 5);
        len += 5;
    }
    *out_len = len;
    return b;
}

/* ------------------------------------------------------------ white-box */

static int parse_w(const char *text, int writes, ok_request *req)
{
    static char buf[4096];
    size_t n = strlen(text);
    memcpy(buf, text, n + 1);
    memset(req, 0, sizeof *req);
    return ok__parse_request_ex(buf, n, 8080, writes, req);
}

#define H "Host: 127.0.0.1:8080\r\n"

static void test_parse_unit(void)
{
    ok_request q;
    CHECK("PUT with Content-Length", parse_w("PUT /a HTTP/1.1\r\n" H "Content-Length: 5\r\n\r\n", 1, &q) == 0 &&
                                         q.is_write && q.body_mode == OK_BODY_LENGTH && q.content_length == 5 &&
                                         strcmp(q.method, "PUT") == 0);
    CHECK("19-digit length ok", parse_w("POST / HTTP/1.1\r\n" H "Content-Length: 9999999999999999999\r\n\r\n", 1,
                                        &q) == 0 && q.content_length == 9999999999999999999ULL);
    CHECK(">1 GiB, >4 GiB, 1 TiB and 1 TiB+1 lengths parsed exact",
          parse_w("PUT / HTTP/1.1\r\n" H "Content-Length: 1073741825\r\n\r\n", 1, &q) == 0 &&
              q.content_length == 1073741825ULL &&
              parse_w("PUT / HTTP/1.1\r\n" H "Content-Length: 4294967297\r\n\r\n", 1, &q) == 0 &&
              q.content_length == 4294967297ULL &&
              parse_w("PUT / HTTP/1.1\r\n" H "Content-Length: 1099511627776\r\n\r\n", 1, &q) == 0 &&
              q.content_length == 1099511627776ULL &&
              parse_w("PUT / HTTP/1.1\r\n" H "Content-Length: 1099511627777\r\n\r\n", 1, &q) == 0 &&
              q.content_length == 1099511627777ULL &&
              parse_w("PUT / HTTP/1.1\r\n" H "Content-Length: 18446744073709551616\r\n\r\n", 1, &q) == 400);
    CHECK("Content-Length 0 = no body", parse_w("POST / HTTP/1.1\r\n" H "Content-Length: 0\r\n\r\n", 1, &q) == 0 &&
                                            q.body_mode == OK_BODY_NONE);
    CHECK("no framing = no body", parse_w("DELETE /x HTTP/1.1\r\n" H "\r\n", 1, &q) == 0 && q.is_write &&
                                      q.body_mode == OK_BODY_NONE);
    {
        static const char *bad[] = { "Content-Length: 5\r\nContent-Length: 5\r\n", "Content-Length: 5, 5\r\n",
                                     "Content-Length: +5\r\n", "Content-Length: -1\r\n", "Content-Length: 0x5\r\n",
                                     "Content-Length:\r\n", "Content-Length: 1 2\r\n",
                                     "Content-Length: 10000000000000000000\r\n",
                                     "Transfer-Encoding: chunked\r\nContent-Length: 5\r\n",
                                     "Transfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n",
                                     "Expect: 100-continue\r\nExpect: 100-continue\r\n",
                                     "Sec-Fetch-Site: none\r\nSec-Fetch-Site: none\r\n" };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(bad); i++) {
            char t[512];
            snprintf(t, sizeof t, "POST / HTTP/1.1\r\n" H "%s\r\n", bad[i]);
            if (parse_w(t, 1, &q) != 400) all = 0, printf("# bad framing accepted: %s", bad[i]);
        }
        CHECK("duplicate/list/signed/hex/overflow/CL+TE framing -> 400", all);
    }
    CHECK("chunked (any case)", parse_w("PATCH / HTTP/1.1\r\n" H "Transfer-Encoding: ChUnKeD\r\n\r\n", 1, &q) == 0 &&
                                    q.body_mode == OK_BODY_CHUNKED);
    CHECK("other codings -> 501", parse_w("PUT / HTTP/1.1\r\n" H "Transfer-Encoding: gzip, chunked\r\n\r\n", 1, &q) ==
                                          501 &&
                                      parse_w("PUT / HTTP/1.1\r\n" H "Transfer-Encoding: chunked, chunked\r\n\r\n", 1,
                                              &q) == 501 &&
                                      parse_w("PUT / HTTP/1.1\r\n" H "Transfer-Encoding: identity\r\n\r\n", 1, &q) == 501);
    CHECK("Expect: 100-continue", parse_w("PUT / HTTP/1.1\r\n" H "Expect: 100-Continue\r\nContent-Length: 1\r\n\r\n", 1,
                                          &q) == 0 && q.expect_continue);
    CHECK("other Expect -> 417", parse_w("PUT / HTTP/1.1\r\n" H "Expect: something\r\n\r\n", 1, &q) == 417);
    CHECK("Sec-Fetch-Site cross-site/same-site -> 403",
          parse_w("POST / HTTP/1.1\r\n" H "Sec-Fetch-Site: cross-site\r\n\r\n", 1, &q) == 403 &&
              parse_w("POST / HTTP/1.1\r\n" H "Sec-Fetch-Site: same-site\r\n\r\n", 1, &q) == 403 &&
              parse_w("POST / HTTP/1.1\r\n" H "Sec-Fetch-Site: SAME-ORIGIN\r\n\r\n", 1, &q) == 403);
    CHECK("Sec-Fetch-Site same-origin/none ok",
          parse_w("POST / HTTP/1.1\r\n" H "Sec-Fetch-Site: same-origin\r\n\r\n", 1, &q) == 0 &&
              parse_w("POST / HTTP/1.1\r\n" H "Sec-Fetch-Site: none\r\n\r\n", 1, &q) == 0);
    CHECK("foreign Origin on a write -> 403",
          parse_w("POST / HTTP/1.1\r\n" H "Origin: http://evil.example\r\nContent-Length: 1\r\n\r\n", 1, &q) == 403 &&
              parse_w("POST / HTTP/1.1\r\n" H "Origin: null\r\n\r\n", 1, &q) == 403 &&
              parse_w("POST / HTTP/1.1\r\n" H "Origin: http://127.0.0.1:8081\r\n\r\n", 1, &q) == 403 &&
              parse_w("POST / HTTP/1.1\r\n" H "Origin: http://localhost:8080\r\n\r\n", 1, &q) == 0);
    {
        static const char *dav[] = { "PROPFIND", "PROPPATCH", "MKCOL", "COPY", "MOVE", "LOCK", "UNLOCK", "PATCH" };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(dav); i++) {
            char t[256];
            snprintf(t, sizeof t, "%s /d HTTP/1.1\r\n" H "\r\n", dav[i]);
            if (parse_w(t, 1, &q) != 0 || !q.is_write || parse_w(t, 0, &q) != 405) all = 0;
        }
        CHECK("WebDAV verbs: writes only when enabled", all);
    }
    CHECK("OPTIONS: write_handler only when enabled",
          parse_w("OPTIONS / HTTP/1.1\r\n" H "\r\n", 1, &q) == 0 && q.is_write &&
              parse_w("OPTIONS / HTTP/1.1\r\n" H "\r\n", 0, &q) == 405 &&
              parse_w("OPTIONS / HTTP/1.1\r\n" H "Content-Length: 1\r\n\r\n", 0, &q) == 400 &&
              parse_w("OPTIONS / HTTP/1.1\r\n" H "Sec-Fetch-Site: cross-site\r\n\r\n", 1, &q) == 403 &&
              parse_w("OPTIONS / HTTP/1.1\r\n" H "Origin: http://evil.example\r\n\r\n", 1, &q) == 403 &&
              parse_w("OPTIONS * HTTP/1.1\r\n" H "\r\n", 1, &q) == 400);
    CHECK("TRACE/lowercase still 405 with writes",
          parse_w("TRACE / HTTP/1.1\r\n" H "\r\n", 1, &q) == 405 &&
              parse_w("post / HTTP/1.1\r\n" H "\r\n", 1, &q) == 405);
    CHECK("writes off: 0.2 rules (POST 405, body 400, TE 400)",
          parse_w("POST / HTTP/1.1\r\n" H "\r\n", 0, &q) == 405 &&
              parse_w("POST / HTTP/1.1\r\n" H "Content-Length: 5\r\n\r\n", 0, &q) == 400 &&
              parse_w("PUT / HTTP/1.1\r\n" H "Transfer-Encoding: chunked\r\n\r\n", 0, &q) == 400 &&
              parse_w("POST / HTTP/1.1\r\n" H "Content-Length: 0\r\n\r\n", 0, &q) == 405);
    CHECK("writes on: GET/HEAD keep refusing bodies",
          parse_w("GET / HTTP/1.1\r\n" H "Content-Length: 3\r\n\r\n", 1, &q) == 400 &&
              parse_w("HEAD / HTTP/1.1\r\n" H "Transfer-Encoding: chunked\r\n\r\n", 1, &q) == 400 &&
              parse_w("GET / HTTP/1.1\r\n" H "Content-Length: 0\r\n\r\n", 1, &q) == 0 && !q.is_write);
    {
        char head[OK_HEAD_MAX];
        CHECK("405 Allow lists write methods only when enabled",
              ok__head_ex(head, sizeof head, 405, "application/json", 2, NULL, 1) &&
                  strstr(head, "\r\nAllow: GET, HEAD, POST, PUT, PATCH, DELETE, PROPFIND, PROPPATCH, MKCOL, COPY, "
                               "MOVE, LOCK, UNLOCK, OPTIONS\r\n") &&
                  ok__head_ex(head, sizeof head, 405, "application/json", 2, NULL, 0) &&
                  strstr(head, "\r\nAllow: GET, HEAD\r\n"));
    }
}

static void test_setters_unit(void)
{
    static ok_response res, res2;
    ok_request q;
    char head[OK_HEAD_MAX];
    int p[2], sp[2], fd, wfd, base = count_fds();
    long long size = MAIN_SIZE;

    memset(&res, 0, sizeof res);
    CHECK("empty 204", ok_res_empty(&res, 204) == 0 && res.status == 204 && res.len == 0 && !res.mime[0]);
    ok__head(head, sizeof head, 204, res.mime, 0, &res);
    CHECK("204 head: no Content-Type/Length", !strstr(head, "\r\nContent-Length:") && !strstr(head, "\r\nContent-Type:") &&
                                                  strncmp(head, "HTTP/1.1 204 No Content\r\n", 25) == 0);
    CHECK("empty 201", ok_res_empty(&res, 201) == 0);
    ok__head(head, sizeof head, 201, res.mime, 0, &res);
    CHECK("201 empty head: Content-Length 0, no type",
          strstr(head, "\r\nContent-Length: 0\r\n") && !strstr(head, "\r\nContent-Type:"));
    errno = 0;
    CHECK("empty: bad statuses EINVAL, previous kept",
          ok_res_empty(&res, 205) == -1 && errno == EINVAL && ok_res_empty(&res, 304) == -1 &&
              ok_res_empty(&res, 199) == -1 && ok_res_empty(&res, 600) == -1 && ok_res_empty(NULL, 204) == -1 &&
              res.status == 201);

    if (pipe(p) != 0 || socketpair(AF_UNIX, SOCK_STREAM, 0, sp) != 0) {
        CHECK("pipe", 0);
        return;
    }
    fd = open(g_main_path, O_RDONLY);
    wfd = open(g_main_path, O_WRONLY);
    errno = 0;
    CHECK("file: pipe/write-only/-1/bad mime -> EINVAL, previous kept",
          ok_res_file(&res, NULL, p[0], "a/b") == -1 && errno == EINVAL &&
              ok_res_file(&res, NULL, wfd, "a/b") == -1 && ok_res_file(&res, NULL, -1, "a/b") == -1 &&
              ok_res_file(&res, NULL, fd, "bad\r\nmime") == -1 && ok_res_file(&res, NULL, fd, NULL) == -1 &&
              ok_res_file(&res, NULL, fd, "") == -1 && res.status == 201 && res.kind == OK_RK_BODY);
    CHECK("file: full 200", ok_res_file(&res, NULL, fd, "video/mp4") == 0 && res.kind == OK_RK_FILE &&
                                res.status == 200 && res.fd != fd && res.file_off == 0 && res.file_len == size &&
                                !res.crange && count_fds() == base + 7);
    ok__head(head, sizeof head, res.status, res.mime, res.len, &res);
    CHECK("file head: length, type, Accept-Ranges", strstr(head, "\r\nContent-Type: video/mp4\r\nContent-Length: 3145733\r\n") &&
                                                        strstr(head, "\r\nAccept-Ranges: bytes\r\n") &&
                                                        !strstr(head, "Content-Range"));
    CHECK("file: dup is close-on-exec", (fcntl(res.fd, F_GETFD) & FD_CLOEXEC) != 0);
    CHECK("cache on a file reply", ok_res_cache(&res, "v1", 1) == 0 && res.immutable);
    CHECK("json replaces the file and closes the dup", ok_res_error(&res, 404, "x") == 0 &&
                                                            res.kind == OK_RK_BODY && count_fds() == base + 6);
    CHECK("sse: regular file / write end / -1 -> EINVAL",
          ok_res_sse(&res, fd) == -1 && errno == EINVAL && ok_res_sse(&res, p[1]) == -1 &&
              ok_res_sse(&res, -1) == -1 && res.status == 404);
    CHECK("sse: pipe read end", ok_res_sse(&res, p[0]) == 0 && res.kind == OK_RK_SSE && res.status == 200 &&
                                    strcmp(res.mime, "text/event-stream") == 0 &&
                                    (fcntl(res.fd, F_GETFL) & O_NONBLOCK) && count_fds() == base + 7);
    ok__head(head, sizeof head, res.status, res.mime, res.len, &res);
    CHECK("sse head: event-stream, no-store, no Content-Length",
          strstr(head, "\r\nContent-Type: text/event-stream\r\n") && strstr(head, "Cache-Control: no-store\r\n") &&
              !strstr(head, "Content-Length"));
    CHECK("cache on an event stream: EINVAL", ok_res_cache(&res, "v1", 0) == -1 && errno == EINVAL);
    CHECK("X- header on an event stream ok", ok_res_header(&res, "X-Stream", "1") == 0);
    CHECK("sse: AF_UNIX stream socket", ok_res_sse(&res, sp[0]) == 0 && res.kind == OK_RK_SSE &&
                                            count_fds() == base + 7);
    CHECK("304 replaces the stream and closes it", ok_res_not_modified(&res, "e") == 0 && res.kind == OK_RK_BODY &&
                                                       count_fds() == base + 6);
    /* Ranges, white-box: parse real request heads. */
    {
        static const struct { const char *hdr; int status; long long off, len; } rc[] = {
            { "Range: bytes=0-0\r\n", 206, 0, 1 },
            { "Range: bytes=10-19\r\n", 206, 10, 10 },
            { "Range: bytes=-5\r\n", 206, MAIN_SIZE - 5, 5 },
            { "Range: bytes=3145700-\r\n", 206, 3145700, MAIN_SIZE - 3145700 },
            { "Range: bytes=3145732-3145732\r\n", 206, MAIN_SIZE - 1, 1 },
            { "Range: bytes=0-99999999999999999999999\r\n", 206, 0, MAIN_SIZE },
            { "Range: bytes=-99999999\r\n", 206, 0, MAIN_SIZE },
            { "Range: BYTES=1-2\r\n", 206, 1, 2 },
            { "Range: bytes=3145733-\r\n", 416, 0, 0 },
            { "Range: bytes=99999999999999999999999-\r\n", 416, 0, 0 },
            { "Range: bytes=-0\r\n", 416, 0, 0 },
            { "Range: bytes=5-2\r\n", 200, 0, MAIN_SIZE },
            { "Range: bytes=0-1,5-6\r\n", 200, 0, MAIN_SIZE },
            { "Range: bytes=0-1, 5-6\r\n", 200, 0, MAIN_SIZE },
            { "Range: items=0-1\r\n", 200, 0, MAIN_SIZE },
            { "Range: bytes= 0-1\r\n", 200, 0, MAIN_SIZE },
            { "Range: bytes=-\r\n", 200, 0, MAIN_SIZE },
            { "Range: bytes=a-b\r\n", 200, 0, MAIN_SIZE },
            { "Range: bytes=0-0\r\nIf-Range: \"x\"\r\n", 200, 0, MAIN_SIZE },
            { "Range: bytes=0-0\r\nRange: bytes=1-1\r\n", 200, 0, MAIN_SIZE },
        };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(rc); i++) {
            char t[512];
            int st;
            snprintf(t, sizeof t, "GET /f HTTP/1.1\r\n" H "%s\r\n", rc[i].hdr);
            memset(&res2, 0, sizeof res2);
            if (parse_w(t, 0, &q) != 0 || ok_res_file(&res2, &q, fd, "a/b") != 0) {
                all = 0;
                continue;
            }
            st = res2.status;
            if (st != rc[i].status ||
                (st != 416 && (res2.kind != OK_RK_FILE || res2.file_off != rc[i].off || res2.file_len != rc[i].len ||
                               res2.crange != (st == 206))) ||
                (st == 416 && (res2.kind != OK_RK_BODY || res2.crange != 2 || res2.file_size != MAIN_SIZE))) {
                all = 0;
                printf("# range case %zu (%s) -> %d off %lld len %lld\n", i, rc[i].hdr, st, res2.file_off,
                       res2.file_len);
            }
            ok__res_reset(&res2);
        }
        CHECK("single ranges: 206/416/ignored", all && count_fds() == base + 6);
        parse_w("GET /f HTTP/1.1\r\n" H "Range: bytes=10-19\r\n\r\n", 0, &q);
        ok_res_file(&res2, &q, fd, "a/b");
        ok__head(head, sizeof head, res2.status, res2.mime, res2.len, &res2);
        CHECK("206 head", strncmp(head, "HTTP/1.1 206 Partial Content\r\n", 30) == 0 &&
                              strstr(head, "\r\nContent-Length: 10\r\n") &&
                              strstr(head, "\r\nContent-Range: bytes 10-19/3145733\r\n"));
        ok__res_reset(&res2);
        parse_w("HEAD /f HTTP/1.1\r\n" H "Range: bytes=-1\r\n\r\n", 0, &q);
        CHECK("HEAD honours Range like GET", ok_res_file(&res2, &q, fd, "a/b") == 0 && res2.status == 206);
        ok__res_reset(&res2);
        parse_w("POST /f HTTP/1.1\r\n" H "Range: bytes=0-0\r\n\r\n", 1, &q);
        CHECK("write methods ignore Range", ok_res_file(&res2, &q, fd, "a/b") == 0 && res2.status == 200);
        ok__res_reset(&res2);
        parse_w("GET /f HTTP/1.1\r\n" H "Range: bytes=5000000-\r\n\r\n", 0, &q);
        ok_res_file(&res2, &q, fd, "a/b");
        ok__head(head, sizeof head, res2.status, res2.mime, res2.len, &res2);
        CHECK("416 head + JSON body", strncmp(head, "HTTP/1.1 416 Range Not Satisfiable\r\n", 36) == 0 &&
                                          strstr(head, "\r\nContent-Range: bytes */3145733\r\n") &&
                                          strstr(head, "\r\nContent-Type: application/json\r\n") && res2.len > 0);
        CHECK("cache after 416: EINVAL", ok_res_cache(&res2, "x", 0) == -1);
        ok__res_reset(&res2);
    }
    ok__res_reset(&res);
    close(fd);
    close(wfd);
    close(p[0]), close(p[1]), close(sp[0]), close(sp[1]);
    CHECK("white-box setters leak no fd", count_fds() == base);
}

/* ------------------------------------------------------------ uploads */

static void test_uploads(unsigned workers)
{
    server s;
    hres r;
    char name[200], hdr[512];
    const char *mode = workers ? "workers" : "inline";
    int c0;
    size_t clen;
    char *enc;
#define T(what) (snprintf(name, sizeof name, "%s: %s", mode, what), name)

    if (srv_start(&s, workers, 1, 4 * 1024 * 1024, 2000, 0) != 0) {
        CHECK(T("server start"), 0);
        return;
    }
    c0 = calls();
    snprintf(hdr, sizeof hdr, "Content-Length: %d\r\n", 11);
    fetch(s.port, "PUT", "/a/b.txt?x=1", hdr, g_data, 11, &r);
    CHECK(T("PUT small body"), echo_ok(&r, "PUT", "/a/b.txt", g_data, 11) && has(&r, "Connection: close"));
    free(r.buf);
    fetch(s.port, "POST", "/none", NULL, NULL, 0, &r);
    CHECK(T("POST without body: fd -1, size 0"), echo_ok(&r, "POST", "/none", NULL, 0));
    free(r.buf);
    fetch(s.port, "POST", "/zero", "Content-Length: 0\r\n", NULL, 0, &r);
    CHECK(T("POST Content-Length 0"), echo_ok(&r, "POST", "/zero", NULL, 0));
    free(r.buf);
    fetch(s.port, "DELETE", "/x", NULL, NULL, 0, &r);
    CHECK(T("DELETE reaches write_handler"), echo_ok(&r, "DELETE", "/x", NULL, 0));
    free(r.buf);
    fetch(s.port, "PROPFIND", "/dav/", "Content-Length: 5\r\nDepth: 1\r\n", "<x/>\n", 5, &r);
    CHECK(T("PROPFIND with body (method kept)"), echo_ok(&r, "PROPFIND", "/dav/", (const unsigned char *)"<x/>\n", 5));
    free(r.buf);
    fetch(s.port, "MKCOL", "/ping", NULL, NULL, 0, &r);
    CHECK(T("write methods ignore routes"), echo_ok(&r, "MKCOL", "/ping", NULL, 0));
    free(r.buf);

    snprintf(hdr, sizeof hdr, "Content-Length: %d\r\n", UP_BIG);
    fetch(s.port, "PUT", "/big", hdr, g_data, UP_BIG, &r);
    CHECK(T("PUT 3 MiB + 17 (Content-Length), byte-exact"), echo_ok(&r, "PUT", "/big", g_data, UP_BIG));
    free(r.buf);
    {
        static const size_t sizes[] = { 1, 7, 4096, 65536, 100003, 3, 2 * 1024 * 1024 };
        enc = chunked(g_data + 5, UP_BIG, sizes, OK_COUNTOF(sizes), &clen);
        fetch(s.port, "POST", "/chunked", "Transfer-Encoding: chunked\r\n", enc, clen, &r);
        CHECK(T("POST 3 MiB chunked (mixed sizes, hex case, leading zeros)"),
              echo_ok(&r, "POST", "/chunked", g_data + 5, UP_BIG));
        free(r.buf);
        free(enc);
    }
    fetch(s.port, "POST", "/c0", "Transfer-Encoding: chunked\r\n", "0\r\n\r\n", 5, &r);
    CHECK(T("empty chunked body: fd -1"), echo_ok(&r, "POST", "/c0", NULL, 0));
    free(r.buf);
    {
        static const size_t sizes[] = { 1 };
        enc = chunked(g_data, 300, sizes, 1, &clen);
        fetch(s.port, "PATCH", "/tiny", "Transfer-Encoding: chunked\r\n", enc, clen, &r);
        CHECK(T("300 one-byte chunks"), echo_ok(&r, "PATCH", "/tiny", g_data, 300));
        free(r.buf);
        free(enc);
    }
    snprintf(hdr, sizeof hdr, "Content-Length: %d\r\n", 4 * 1024 * 1024);
    fetch(s.port, "PUT", "/max", hdr, g_data, 4 * 1024 * 1024, &r);
    CHECK(T("exactly max_upload accepted"), echo_ok(&r, "PUT", "/max", g_data, 4 * 1024 * 1024));
    free(r.buf);

    /* Expect: 100-continue: interim reply before any body byte. */
    {
        int fd = lo_connect(s.port, 0);
        char buf[64];
        ssize_t n;
        snprintf(hdr, sizeof hdr,
                 "PUT /cont HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nExpect: 100-continue\r\nContent-Length: 70000\r\n\r\n",
                 s.port);
        send_str(fd, hdr);
        n = recv(fd, buf, 25, MSG_WAITALL);
        CHECK(T("100 Continue first"), n == 25 && memcmp(buf, "HTTP/1.1 100 Continue\r\n\r\n", 25) == 0);
        send_all(fd, g_data, 70000);
        read_resp(fd, &r);
        CHECK(T("then the final reply"), echo_ok(&r, "PUT", "/cont", g_data, 70000));
        free(r.buf);
        close(fd);
    }
    c0 = calls();
    snprintf(hdr, sizeof hdr, "Expect: 100-continue\r\nContent-Length: %d\r\n", 4 * 1024 * 1024 + 1);
    fetch(s.port, "PUT", "/over", hdr, NULL, 0, &r);
    CHECK(T("over max_upload + Expect: 413 at once, no 100"),
          r.status == 413 && strncmp(r.buf, "HTTP/1.1 413 Content Too Large\r\n", 32) == 0 &&
              body_is(&r, "{\"error\":\"content too large\"}"));
    free(r.buf);
    fetch(s.port, "PUT", "/x", "Expect: gimme\r\nContent-Length: 1\r\n", "x", 1, &r);
    CHECK(T("Expect other -> 417"), r.status == 417);
    free(r.buf);

    /* Framing errors never reach the handler. */
    {
        static const struct { const char *hdr, *body; int status; } fe[] = {
            { "Content-Length: 1\r\nContent-Length: 1\r\n", "x", 400 },
            { "Content-Length: 1, 1\r\n", "x", 400 },
            { "Content-Length: 1\r\nTransfer-Encoding: chunked\r\n", "1\r\nx\r\n0\r\n\r\n", 400 },
            { "Transfer-Encoding: gzip\r\n", "", 501 },
            { "Transfer-Encoding: chunked\r\n", "5;ext=1\r\nhello\r\n0\r\n\r\n", 400 },
            { "Transfer-Encoding: chunked\r\n", "5\r\nhelloX\r\n0\r\n\r\n", 400 },
            { "Transfer-Encoding: chunked\r\n", "5\r\nhello\r\n0\r\nX-Trailer: 1\r\n\r\n", 400 },
            { "Transfer-Encoding: chunked\r\n", "zz\r\n", 400 },
            { "Transfer-Encoding: chunked\r\n", "5\nhello\r\n0\r\n\r\n", 400 },
            { "Transfer-Encoding: chunked\r\n", " 5\r\nhello\r\n0\r\n\r\n", 400 },
            { "Transfer-Encoding: chunked\r\n", "\r\n", 400 },
            { "Transfer-Encoding: chunked\r\n", "00000000000000005\r\nhello\r\n0\r\n\r\n", 400 },
            { "Transfer-Encoding: chunked\r\n", "5\r\nhello\n0\r\n\r\n", 400 },
            { "Transfer-Encoding: chunked\r\n", "FFFFFFFFFFFFFFFF\r\n", 413 },
            { "Transfer-Encoding: chunked\r\n", "400001\r\n", 413 },
            { "Content-Length: 4194305\r\n", "", 413 },
            { "Content-Length: 99999999999999999\r\n", "", 413 },
        };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(fe); i++) {
            fetch(s.port, "POST", "/bad", fe[i].hdr, fe[i].body, strlen(fe[i].body), &r);
            if (r.status != fe[i].status) {
                all = 0;
                printf("# framing case %zu -> %d (want %d)\n", i, r.status, fe[i].status);
            }
            free(r.buf);
        }
        CHECK(T("malformed/conflicting/oversized framing rejected (400/413/501)"), all);
    }
    /* Cumulative chunked limit: the chunk that would cross max is refused
     * from its size line, before its data. */
    {
        int fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr, "PUT /cum HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nTransfer-Encoding: chunked\r\n\r\n"
                                  "300000\r\n", s.port);
        send_str(fd, hdr);
        send_all(fd, g_data, 0x300000);
        send_str(fd, "\r\n100001\r\n");
        read_resp(fd, &r);
        CHECK(T("chunked total over max_upload -> 413"), r.status == 413);
        free(r.buf);
        close(fd);
    }
    /* Truncated bodies: half-close (400) and abort; handler never runs. */
    {
        int fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr, "PUT /trunc HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nContent-Length: 100000\r\n\r\n", s.port);
        send_str(fd, hdr);
        send_all(fd, g_data, 50000);
        shutdown(fd, SHUT_WR);
        read_resp(fd, &r);
        CHECK(T("truncated Content-Length body -> 400"), r.status == 400);
        free(r.buf);
        close(fd);
        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr, "PUT /trunc HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nTransfer-Encoding: chunked\r\n\r\n"
                                  "1000\r\nabc", s.port);
        send_str(fd, hdr);
        shutdown(fd, SHUT_WR);
        read_resp(fd, &r);
        CHECK(T("truncated chunk -> 400"), r.status == 400);
        free(r.buf);
        close(fd);
        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr, "PUT /trunc HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nTransfer-Encoding: chunked\r\n\r\n"
                                  "3\r\nabc\r\n", s.port);
        send_str(fd, hdr);
        shutdown(fd, SHUT_WR);
        read_resp(fd, &r);
        CHECK(T("chunked without last-chunk -> 400"), r.status == 400);
        free(r.buf);
        close(fd);
        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr, "PUT /trunc HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nContent-Length: 900000\r\n\r\n", s.port);
        send_str(fd, hdr);
        send_all(fd, g_data, 300000);
        {
            struct linger lg = { 1, 0 };
            setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg); /* RST */
        }
        close(fd);
        fetch(s.port, "GET", "/ping", NULL, NULL, 0, &r);
        CHECK(T("aborted upload: server fine"), r.status == 200);
        free(r.buf);
    }
    /* Guards: foreign Origin / cross-site fetch metadata; app access checks. */
    fetch(s.port, "POST", "/g", "Origin: http://evil.example\r\nContent-Length: 1\r\n", "x", 1, &r);
    CHECK(T("cross-origin write -> 403"), r.status == 403);
    free(r.buf);
    fetch(s.port, "DELETE", "/g", "Sec-Fetch-Site: cross-site\r\n", NULL, 0, &r);
    CHECK(T("Sec-Fetch-Site cross-site -> 403"), r.status == 403);
    free(r.buf);
    fetch(s.port, "DELETE", "/g", "Sec-Fetch-Site: same-site\r\n", NULL, 0, &r);
    CHECK(T("Sec-Fetch-Site same-site -> 403"), r.status == 403);
    free(r.buf);
    CHECK(T("rejected requests never reached the handler"), calls() == c0);
    snprintf(hdr, sizeof hdr, "Origin: http://127.0.0.1:%u\r\nSec-Fetch-Site: same-origin\r\nContent-Length: 2\r\n",
             s.port);
    fetch(s.port, "POST", "/g", hdr, "hi", 2, &r);
    CHECK(T("same-origin browser write ok"), echo_ok(&r, "POST", "/g", (const unsigned char *)"hi", 2));
    free(r.buf);
    fetch(s.port, "POST", "/deny", "Content-Length: 2\r\n", "hi", 2, &r);
    CHECK(T("app access check: 401 without token"), r.status == 401 && body_is(&r, "{\"error\":\"denied\"}"));
    free(r.buf);
    fetch(s.port, "POST", "/deny", "X-Token: secret\r\nContent-Length: 2\r\n", "hi", 2, &r);
    CHECK(T("app access check: token accepted"), echo_ok(&r, "POST", "/deny", (const unsigned char *)"hi", 2));
    free(r.buf);
    fetch(s.port, "DELETE", "/empty", NULL, NULL, 0, &r);
    CHECK(T("204 No Content: no type/length/body"),
          r.status == 204 && !has(&r, "\r\nContent-Length:") && !has(&r, "\r\nContent-Type:") && r.body_len == 0);
    free(r.buf);
    fetch(s.port, "PUT", "/created", "Content-Length: 1\r\n", "x", 1, &r);
    CHECK(T("201 empty: Content-Length 0"), r.status == 201 && has(&r, "\r\nContent-Length: 0\r\n") &&
                                               !has(&r, "\r\nContent-Type:") && r.body_len == 0);
    free(r.buf);
    /* Fast path untouched. */
    fetch(s.port, "GET", "/ping", "Content-Length: 3\r\n", "abc", 3, &r);
    CHECK(T("GET with body still 400"), r.status == 400);
    free(r.buf);
    fetch(s.port, "HEAD", "/ping", NULL, NULL, 0, &r);
    CHECK(T("HEAD fast path"), r.status == 200 && r.body_len == 0 && has(&r, "Content-Length: 11"));
    free(r.buf);
    fetch(s.port, "OPTIONS", "/x", NULL, NULL, 0, &r);
    CHECK(T("OPTIONS reaches write_handler"), echo_ok(&r, "OPTIONS", "/x", NULL, 0));
    free(r.buf);
    fetch(s.port, "TRACE", "/x", NULL, NULL, 0, &r);
    CHECK(T("TRACE 405 + full Allow"), r.status == 405 && has(&r, "\r\nAllow: GET, HEAD, POST, PUT, PATCH, DELETE, "
                                                               "PROPFIND, PROPPATCH, MKCOL, COPY, MOVE, LOCK, UNLOCK, "
                                                               "OPTIONS\r\n"));
    free(r.buf);
    CHECK(T("clean stop"), srv_stop(&s) == 0);
#undef T
}

typedef struct up_arg {
    unsigned port;
    int idx, ok;
} up_arg;

static void *upload_thread(void *arg)
{
    up_arg *a = arg;
    hres r;
    char hdr[128], path[32];
    size_t n = 2 * 1024 * 1024 + 512 * 1024 + (size_t)a->idx * 1031;
    const unsigned char *src = g_data + a->idx * 4099;
    snprintf(path, sizeof path, "/up%d", a->idx);
    if (a->idx % 2) {
        static const size_t sizes[] = { 65536, 17, 300000 };
        size_t clen;
        char *enc = chunked(src, n, sizes, OK_COUNTOF(sizes), &clen);
        fetch(a->port, "PUT", path, "Transfer-Encoding: chunked\r\n", enc, clen, &r);
        free(enc);
    } else {
        snprintf(hdr, sizeof hdr, "Content-Length: %zu\r\n", n);
        fetch(a->port, "PUT", path, hdr, src, n, &r);
    }
    a->ok = echo_ok(&r, "PUT", path, src, n);
    free(r.buf);
    return NULL;
}

static void test_concurrent_uploads(void)
{
    server s;
    pthread_t th[8];
    up_arg a[8];
    int all = 1;
    if (srv_start(&s, 2, 1, 0, 5000, 0) != 0) {
        CHECK("concurrent uploads: server start", 0);
        return;
    }
    for (int i = 0; i < 8; i++) {
        a[i].port = s.port, a[i].idx = i, a[i].ok = 0;
        pthread_create(&th[i], NULL, upload_thread, &a[i]);
    }
    for (int i = 0; i < 8; i++) {
        pthread_join(th[i], NULL);
        all &= a[i].ok;
    }
    CHECK("8 concurrent 2.5 MiB uploads (CL + chunked), 2 workers, default cap", all);
    CHECK("concurrent uploads: clean stop", srv_stop(&s) == 0);
}

/* Slow clients: a trickling upload is cut (408) without blocking anyone; an
 * upload that keeps moving MIN_PROGRESS per window may outlast timeout_ms. */
static void test_slow_uploads(void)
{
    server s;
    hres r;
    char hdr[256];
    int fd, c0, base;
    long long t0, t1;
    if (srv_start(&s, 0, 1, 0, 600, 0) != 0) {
        CHECK("slow: server start", 0);
        return;
    }
    base = count_fds();
    c0 = calls();
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr, "PUT /slow HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nContent-Length: 100000\r\n\r\n", s.port);
    send_str(fd, hdr);
    t0 = now_ms();
    {
        int pings_ok = 1;
        struct pollfd q = { fd, POLLIN, 0 };
        for (int i = 0; i < 30; i++) {
            long long p0;
            if (poll(&q, 1, 0) > 0) break; /* the server answered */
            send_all(fd, g_data + i * 10, 10);
            p0 = now_ms();
            fetch(s.port, "GET", "/ping", NULL, NULL, 0, &r);
            if (r.status != 200 || now_ms() - p0 > 300) pings_ok = 0;
            free(r.buf);
            msleep(100);
        }
        CHECK("trickling upload does not block other clients", pings_ok);
    }
    read_resp(fd, &r);
    t1 = now_ms() - t0;
    CHECK("trickling upload cut with 408 near timeout_ms", r.status == 408 && t1 >= 500 && t1 < 2000);
    free(r.buf);
    close(fd);
    CHECK("trickling upload never reached the handler", calls() == c0);
    /* 4 x 70 KiB, 400 ms apart: 1.2 s total > 600 ms timeout, but each
     * window sees >= 64 KiB. */
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr, "PUT /steady HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nContent-Length: %d\r\n\r\n", s.port,
             4 * 70 * 1024);
    send_str(fd, hdr);
    t0 = now_ms();
    for (int i = 0; i < 4; i++) {
        send_all(fd, g_data + i * 70 * 1024, 70 * 1024);
        if (i < 3) msleep(400);
    }
    read_resp(fd, &r);
    CHECK("steady upload outlasting timeout_ms succeeds",
          now_ms() - t0 >= 1100 && echo_ok(&r, "PUT", "/steady", g_data, 4 * 70 * 1024));
    free(r.buf);
    close(fd);
    CHECK("slow uploads: no fd left", fds_settle(base, 2000) == base);
    /* Stop while an upload is in progress: dropped at once, handler never runs. */
    c0 = calls();
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr, "PUT /stop HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nContent-Length: 1000000\r\n\r\n", s.port);
    send_str(fd, hdr);
    send_all(fd, g_data, 200000);
    msleep(100);
    CHECK("stop during upload", srv_stop(&s) == 0 && s.stopped_in < 500 && calls() == c0);
    read_resp(fd, &r);
    CHECK("stopped upload got no reply", r.status == 0);
    free(r.buf);
    close(fd);
}

/* A spool name that cannot be unlinked would keep the body reachable: the
 * upload is refused before a byte is written (fail closed). */
static void test_spool_unlink_fails(void)
{
    server s;
    hres r;
    int c0, names = 0, empty = 0;
    DIR *d;
    struct dirent *e;
    atomic_store(&g_fi_spool, 1);
    if (srv_start(&s, 0, 1, 0, 2000, 0) != 0) {
        atomic_store(&g_fi_spool, 0);
        CHECK("spool unlink: server start", 0);
        return;
    }
    c0 = calls();
    fetch(s.port, "PUT", "/x", "Content-Length: 1000\r\n", g_data, 1000, &r);
    CHECK("spool unlink fails: upload refused with 500", r.status == 500);
    free(r.buf);
    CHECK("spool unlink fails: handler never runs", calls() == c0);
    CHECK("spool unlink fails: server stops", srv_stop(&s) == 0);
    atomic_store(&g_fi_spool, 0);
    if ((d = opendir(g_spool)) != NULL) { /* the name left behind holds no body byte */
        while ((e = readdir(d)) != NULL) {
            char path[512];
            struct stat st;
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            snprintf(path, sizeof path, "%s/%s", g_spool, e->d_name);
            names++;
            if (stat(path, &st) == 0 && st.st_size == 0) empty++;
            unlink(path);
        }
        closedir(d);
    }
    CHECK("spool unlink fails: nothing written to the name left behind", names == 1 && empty == 1);
}

/* An inline handler earlier in the same poll batch holds the loop past an
 * upload's deadline: the upload must not be read on or reach the handler.
 * Slots go in connect order, so g (0) runs before u (2) in the batch that n
 * (1) builds up by holding the loop first. Returns u's status. */
static int upload_behind(unsigned port, long nap_ms, int *handled)
{
    char hdr[256];
    hres r;
    int g = lo_connect(port, 0), n = lo_connect(port, 0), u = lo_connect(port, 0), st, c0;
    msleep(50);
    c0 = calls();
    snprintf(hdr, sizeof hdr, "PUT /late HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nContent-Length: 1000\r\n\r\n", port);
    send_str(u, hdr);
    send_all(u, g_data, 10);
    msleep(100); /* u in C_BODY, deadline in 1000 ms */
    snprintf(hdr, sizeof hdr, "GET /nap?ms=300 HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", port);
    send_str(n, hdr);
    msleep(100); /* n's handler holds the loop: g and u become readable together */
    snprintf(hdr, sizeof hdr, "GET /nap?ms=%ld HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", nap_ms, port);
    send_str(g, hdr);
    send_all(u, g_data + 10, 990);
    read_resp(u, &r);
    st = r.status;
    if (st == 200 && !echo_ok(&r, "PUT", "/late", g_data, 1000)) st = -1;
    free(r.buf);
    *handled = calls() - c0;
    read_resp(g, &r);
    if (r.status != 200) st = -2;
    free(r.buf);
    read_resp(n, &r);
    if (r.status != 200) st = -3;
    free(r.buf);
    close(g);
    close(n);
    close(u);
    return st;
}

static void test_upload_after_inline_delay(void)
{
    server s;
    int handled = -1, st;
    if (srv_start(&s, 0, 1, 0, 1000, 0) != 0) {
        CHECK("inline delay: server start", 0);
        return;
    }
    st = upload_behind(s.port, 100, &handled);
    CHECK("upload finishing in time behind an inline handler still runs", st == 200 && handled == 1);
    st = upload_behind(s.port, 1500, &handled);
    CHECK("upload overtaken by an inline handler: 408", st == 408);
    CHECK("upload overtaken by an inline handler: handler never runs", handled == 0);
    CHECK("inline delay: server stops", srv_stop(&s) == 0);
}

/* ------------------------------------------------------------ downloads */

static void test_downloads(unsigned workers)
{
    server s;
    hres r;
    char name[200];
    const char *mode = workers ? "workers" : "inline";
#define T(what) (snprintf(name, sizeof name, "%s: %s", mode, what), name)
    if (srv_start(&s, workers, 0, 0, 2000, 0) != 0) {
        CHECK(T("server start"), 0);
        return;
    }
    fetch(s.port, "GET", "/file", NULL, NULL, 0, &r);
    CHECK(T("GET file 3 MiB + 5, byte-exact"),
          r.status == 200 && has(&r, "\r\nContent-Length: 3145733\r\n") && has(&r, "\r\nAccept-Ranges: bytes\r\n") &&
              has(&r, "Cache-Control: no-store") && r.body_len == MAIN_SIZE && memcmp(r.body, g_data, MAIN_SIZE) == 0);
    free(r.buf);
    fetch(s.port, "HEAD", "/file", NULL, NULL, 0, &r);
    CHECK(T("HEAD file: headers only"), r.status == 200 && has(&r, "\r\nContent-Length: 3145733\r\n") &&
                                            r.body_len == 0);
    free(r.buf);
    fetch(s.port, "GET", "/file?etag=1", NULL, NULL, 0, &r);
    CHECK(T("file + ETag"), r.status == 200 && has(&r, "\r\nETag: \"f1\"\r\n") && r.body_len == MAIN_SIZE);
    free(r.buf);
    {
        static const struct { const char *range; long long off, len; } rr[] = {
            { "bytes=0-0", 0, 1 }, { "bytes=1000-200999", 1000, 200000 }, { "bytes=-5", MAIN_SIZE - 5, 5 },
            { "bytes=3145732-", MAIN_SIZE - 1, 1 }, { "bytes=17-", 17, MAIN_SIZE - 17 },
            { "bytes=2000000-99999999", 2000000, MAIN_SIZE - 2000000 },
        };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(rr); i++) {
            char h2[128], cr[128];
            snprintf(h2, sizeof h2, "Range: %s\r\n", rr[i].range);
            snprintf(cr, sizeof cr, "\r\nContent-Range: bytes %lld-%lld/%d\r\n", rr[i].off,
                     rr[i].off + rr[i].len - 1, MAIN_SIZE);
            fetch(s.port, "GET", "/file", h2, NULL, 0, &r);
            if (r.status != 206 || !has(&r, cr) || r.body_len != (size_t)rr[i].len ||
                memcmp(r.body, g_data + rr[i].off, (size_t)rr[i].len) != 0) {
                all = 0;
                printf("# range %s -> %d len %zu\n", rr[i].range, r.status, r.body_len);
            }
            free(r.buf);
        }
        CHECK(T("206 ranges byte-exact"), all);
    }
    fetch(s.port, "GET", "/file", "Range: bytes=3145733-\r\n", NULL, 0, &r);
    CHECK(T("416 past the end"), r.status == 416 && has(&r, "\r\nContent-Range: bytes */3145733\r\n") &&
                                     body_is(&r, "{\"error\":\"range not satisfiable\"}"));
    free(r.buf);
    fetch(s.port, "HEAD", "/file", "Range: bytes=-10\r\n", NULL, 0, &r);
    CHECK(T("HEAD + Range: 206 headers, no body"),
          r.status == 206 && has(&r, "\r\nContent-Length: 10\r\n") && r.body_len == 0);
    free(r.buf);
    fetch(s.port, "GET", "/file", "Range: bytes=0-0,10-20\r\n", NULL, 0, &r);
    CHECK(T("multiple ranges: full 200"), r.status == 200 && r.body_len == MAIN_SIZE);
    free(r.buf);
    fetch(s.port, "GET", "/file", "Range: bytes=0-0\r\nIf-Range: \"zz\"\r\n", NULL, 0, &r);
    CHECK(T("If-Range: full 200"), r.status == 200 && r.body_len == MAIN_SIZE);
    free(r.buf);
    fetch(s.port, "GET", "/file?w=empty", NULL, NULL, 0, &r);
    CHECK(T("empty file: 200, length 0"), r.status == 200 && has(&r, "\r\nContent-Length: 0\r\n") && r.body_len == 0);
    free(r.buf);
    fetch(s.port, "GET", "/file?w=empty", "Range: bytes=0-\r\n", NULL, 0, &r);
    CHECK(T("empty file + Range: 416"), r.status == 416 && has(&r, "bytes */0\r\n"));
    free(r.buf);
    fetch(s.port, "GET", "/file?w=empty", "Range: bytes=-5\r\n", NULL, 0, &r);
    CHECK(T("empty file + suffix range: 200, empty"), r.status == 200 && has(&r, "\r\nContent-Length: 0\r\n") &&
                                                         r.body_len == 0);
    free(r.buf);
    CHECK(T("clean stop"), srv_stop(&s) == 0);
#undef T
}

/* Stalled and vanishing readers release the file at once / at the window. */
static void test_download_cancel(void)
{
    server s;
    hres r;
    char hdr[256];
    int fd, base;
    long long t0;
    size_t got = 0;
    if (srv_start(&s, 1, 0, 0, 600, 0) != 0) {
        CHECK("download cancel: server start", 0);
        return;
    }
    base = count_fds();
    /* Disconnect after 100 KiB. */
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr, "GET /file?w=big HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", s.port);
    send_str(fd, hdr);
    while (got < 100 * 1024) {
        char buf[16384];
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    CHECK("client gone mid-download: file and socket released", fds_settle(base, 2000) == base);
    /* Stalled reader (tiny receive buffer): cut after a window without progress. */
    fd = lo_connect(s.port, 4096);
    send_str(fd, hdr);
    t0 = now_ms();
    msleep(1500);
    {
        int pings = 1;
        fetch(s.port, "GET", "/ping", NULL, NULL, 0, &r);
        pings = r.status == 200;
        free(r.buf);
        CHECK("stalled download does not block others", pings);
    }
    read_resp(fd, &r);
    CHECK("stalled reader cut before the whole 16 MiB", r.status == 200 && r.len < BIG_SIZE && now_ms() - t0 < 12000);
    free(r.buf);
    close(fd);
    CHECK("stalled download: no fd left", fds_settle(base, 2000) == base);
    /* Stop with a stalled download in flight: drained for at most ~1 s. */
    fd = lo_connect(s.port, 4096);
    send_str(fd, hdr);
    msleep(100);
    CHECK("stop with a stalled download returns within the drain", srv_stop(&s) == 0 && s.stopped_in < 1500);
    close(fd);
}

/* A send that stalls past the stop drain: the next file chunk is not read
 * any more, the reply is cut where it is. */
static void test_download_no_read_after_drain(void)
{
    server s;
    char hdr[256], buf[16384];
    size_t got = 0;
    long long t0;
    ssize_t k;
    int fd;
    if (srv_start(&s, 0, 0, 0, 5000, 0) != 0) {
        CHECK("drain read: server start", 0);
        return;
    }
    atomic_store(&g_fi_slept, 0);
    atomic_store(&g_fi_late, 0);
    fd = lo_connect(s.port, 262144);
    snprintf(hdr, sizeof hdr, "GET /file?w=big HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", s.port);
    send_str(fd, hdr);
    while (got < 512 * 1024 && (k = recv(fd, buf, sizeof buf, 0)) > 0) got += (size_t)k;
    ok_app_stop(s.app);
    for (t0 = now_ms(); now_ms() - t0 < 150;) { /* keep it flowing into the drain */
        if ((k = recv(fd, buf, sizeof buf, 0)) <= 0) break;
        got += (size_t)k;
        msleep(5);
    }
    atomic_store(&g_fi_slow, 1);
    while ((k = recv(fd, buf, sizeof buf, 0)) > 0) got += (size_t)k;
    CHECK("drain read: server stops", srv_stop(&s) == 0);
    atomic_store(&g_fi_slow, 0);
    CHECK("drain read: the send stalled past the drain", atomic_load(&g_fi_slept) == 1);
    CHECK("drain read: no file chunk read after the drain ended", atomic_load(&g_fi_late) == 0);
    CHECK("drain read: reply cut short", got < BIG_SIZE);
    atomic_store(&g_fi_slept, 0);
    close(fd);
}

/* Read `want` bytes in `chunk` pieces every `every` ms (a steady reader well
 * above the minimum rate). Returns bytes read before EOF/error/`want`. */
static size_t steady_read(int fd, size_t want, size_t chunk, long every)
{
    static char buf[1 << 16];
    size_t got = 0;
    if (chunk > sizeof buf) chunk = sizeof buf;
    while (got < want) {
        size_t part = 0;
        while (part < chunk) {
            ssize_t n = recv(fd, buf, chunk - part, 0);
            if (n <= 0) return got + part;
            part += (size_t)n;
        }
        got += part;
        msleep(every);
    }
    return got;
}

/* Large kernel send buffers make POLLOUT rare for a steady reader: the
 * deadline must follow bytes the client actually took, not POLLOUT. 200 ms
 * timeout -> 320 KB/s minimum; the client reads ~1.6 MB/s. On Darwin, loopback
 * TCP auto-scaling grows SO_RCVBUF to ~1.5 MiB and batches SWS window updates
 * in ~588 KiB quanta (~420-450 ms at 1.4 MB/s), so use a 600 ms window there
 * (still ~7x shorter than the ~4.3 s 6 MiB transfer). */
static void test_steady_readers(void)
{
    server s;
    char hdr[256];
    int fd;
    size_t got;
#if defined(__APPLE__)
    const unsigned steady_timeout_ms = 600;
#else
    const unsigned steady_timeout_ms = 200;
#endif
    if (srv_start(&s, 1, 0, 0, steady_timeout_ms, 0) != 0) {
        CHECK("steady: server start", 0);
        return;
    }
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr, "GET /file?w=big HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", s.port);
    send_str(fd, hdr);
    got = steady_read(fd, 6 * 1024 * 1024, 32 * 1024, 20);
    printf("# steady file reader: %zu bytes before close\n", got);
    CHECK("steady file reader above the minimum rate is not cut", got >= 6 * 1024 * 1024);
    close(fd);
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr, "GET /sse?mode=flood HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", s.port);
    send_str(fd, hdr);
    got = steady_read(fd, 6 * 1024 * 1024, 32 * 1024, 20);
    printf("# steady event-stream reader: %zu bytes before close\n", got);
    CHECK("steady event-stream reader behind a fast producer is throttled, not cut", got >= 6 * 1024 * 1024);
    close(fd);
    CHECK("steady: clean stop", srv_stop(&s) == 0);
    join_producers();
}

/* ------------------------------------------------------------ SSE */

typedef struct sse_arg {
    unsigned port;
    int n, delay, ok;
} sse_arg;

static void *sse_client(void *arg)
{
    sse_arg *a = arg;
    hres r;
    char target[64];
    char *w = malloc(64 * 1024);
    snprintf(target, sizeof target, "/sse?n=%d&delay=%d", a->n, a->delay);
    fetch(a->port, "GET", target, NULL, NULL, 0, &r);
    expected_events(w, 64 * 1024, a->n);
    a->ok = r.status == 200 && has(&r, "\r\nContent-Type: text/event-stream\r\n") && !has(&r, "Content-Length") &&
            body_is(&r, w);
    free(w);
    free(r.buf);
    return NULL;
}

static producer *last_producer(void)
{
    producer *p = NULL;
    pthread_mutex_lock(&g_mu);
    if (g_nprod) p = &g_prod[g_nprod - 1];
    pthread_mutex_unlock(&g_mu);
    return p;
}

static int wait_epipe(producer *p, long ms)
{
    long long end = now_ms() + ms;
    int e = 0;
    while (!e && now_ms() < end) {
        pthread_mutex_lock(&g_mu);
        e = p->epipe;
        pthread_mutex_unlock(&g_mu);
        if (!e) msleep(10);
    }
    return e;
}

static double cpu_ms(void)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec * 1000.0 + ru.ru_utime.tv_usec / 1000.0 + ru.ru_stime.tv_sec * 1000.0 +
           ru.ru_stime.tv_usec / 1000.0;
}

static void test_sse(unsigned workers)
{
    server s;
    hres r;
    char name[200], want[4096], hdr[256];
    const char *mode = workers ? "workers" : "inline";
    int base;
#define T(what) (snprintf(name, sizeof name, "%s: %s", mode, what), name)
    if (srv_start(&s, workers, 0, 0, 800, 64) != 0) {
        CHECK(T("server start"), 0);
        return;
    }
    base = count_fds();
    fetch(s.port, "GET", "/sse?n=5", NULL, NULL, 0, &r);
    expected_events(want, sizeof want, 5);
    CHECK(T("5 events then EOF"), r.status == 200 && has(&r, "\r\nContent-Type: text/event-stream\r\n") &&
                                      has(&r, "\r\nCache-Control: no-store\r\n") && !has(&r, "Content-Length") &&
                                      body_is(&r, want));
    free(r.buf);
    fetch(s.port, "HEAD", "/sse", NULL, NULL, 0, &r);
    CHECK(T("HEAD event stream: headers only"), r.status == 200 && r.body_len == 0 &&
                                                    has(&r, "text/event-stream"));
    free(r.buf);
    join_producers();
    /* 16 concurrent streams of 40 events while plain requests stay fast. */
    {
        pthread_t th[16];
        sse_arg a[16];
        int all = 1, pings = 1;
        for (int i = 0; i < 16; i++) {
            a[i].port = s.port, a[i].n = 40, a[i].delay = 3 + i % 3, a[i].ok = 0;
            pthread_create(&th[i], NULL, sse_client, &a[i]);
        }
        msleep(30);
        for (int i = 0; i < 10; i++) {
            long long t = now_ms();
            fetch(s.port, "GET", "/ping", NULL, NULL, 0, &r);
            if (r.status != 200 || now_ms() - t > 400) pings = 0;
            free(r.buf);
        }
        for (int i = 0; i < 16; i++) {
            pthread_join(th[i], NULL);
            all &= a[i].ok;
        }
        CHECK(T("16 concurrent streams x 40 events exact"), all);
        CHECK(T("plain requests served while streams run (no worker held)"), pings);
        join_producers();
    }
    /* Client cancels: the producer sees EPIPE promptly. */
    {
        int fd = lo_connect(s.port, 0), e;
        char buf[256];
        producer *p;
        snprintf(hdr, sizeof hdr, "GET /sse?mode=forever&delay=20 HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", s.port);
        send_str(fd, hdr);
        recv(fd, buf, sizeof buf, 0);
        msleep(50);
        p = last_producer();
        close(fd);
        e = p && wait_epipe(p, 2000);
        CHECK(T("client close -> producer EPIPE"), e);
        join_producers();
        CHECK(T("cancelled stream: no fd left"), fds_settle(base, 2000) == base);
    }
    /* Backpressure: a client that never reads bounds what the producer can
     * write; then the stalled stream is cut and the producer sees EPIPE. */
    {
        int fd = lo_connect(s.port, 4096), e;
        producer *p;
        snprintf(hdr, sizeof hdr, "GET /sse?mode=flood HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", s.port);
        send_str(fd, hdr);
        msleep(400);
        p = last_producer();
        e = p && wait_epipe(p, 5000);
        if (p) {
            size_t flood, written;
            long long took;
            pthread_mutex_lock(&g_mu);
            flood = p->flood, written = p->written, took = p->epipe_at - p->started;
            pthread_mutex_unlock(&g_mu);
            printf("# flood: first EAGAIN after %zu bytes, %zu written before EPIPE after %lld ms\n", flood,
                   written, took);
            CHECK(T("flooding producer throttled: bounded bytes accepted"),
                  flood > 0 && written < 16 * 1024 * 1024);
            CHECK(T("stalled client cut -> producer EPIPE"), e && took < 5000);
        } else {
            CHECK(T("flood producer started"), 0);
        }
        close(fd);
        join_producers();
        CHECK(T("backpressure: no fd left"), fds_settle(base, 2000) == base);
    }
    CHECK(T("clean stop"), srv_stop(&s) == 0);
    join_producers();
#undef T
}

/* Idle streams cost no CPU and no worker; the stream cap leaves slots for
 * other clients; stop ends every stream at once. */
static void test_sse_idle_cap_stop(void)
{
    server s;
    hres r;
    char hdr[256], buf[512];
    int fds[3], base, pings = 1;
    double c0, c1;
    if (srv_start(&s, 1, 0, 0, 800, 4) != 0) { /* cap = 2 streams */
        CHECK("sse idle: server start", 0);
        return;
    }
    base = count_fds();
    snprintf(hdr, sizeof hdr, "GET /sse?mode=wait HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", s.port);
    for (int i = 0; i < 2; i++) {
        fds[i] = lo_connect(s.port, 0);
        send_str(fds[i], hdr);
        recv(fds[i], buf, sizeof buf, 0); /* head (+ first event) */
    }
    msleep(200);
    c0 = cpu_ms();
    msleep(1200);
    c1 = cpu_ms();
    printf("# idle: %.1f ms CPU over 1.2 s with 2 open streams\n", c1 - c0);
    CHECK("idle streams: (almost) no CPU", c1 - c0 < 60);
    for (int i = 0; i < 3; i++) {
        long long t = now_ms();
        fetch(s.port, "GET", "/ping", NULL, NULL, 0, &r);
        if (r.status != 200 || now_ms() - t > 300) pings = 0;
        free(r.buf);
    }
    CHECK("single worker still free with 2 open streams", pings);
    fetch(s.port, "GET", "/sse?n=1", NULL, NULL, 0, &r);
    CHECK("third stream over the cap -> 503 busy", r.status == 503 && body_is(&r, "{\"error\":\"busy\"}"));
    free(r.buf);
    /* Release the waiting producers: each stream gets event 1 and EOF. */
    pthread_mutex_lock(&g_mu);
    g_go = 1;
    pthread_cond_broadcast(&g_go_cv);
    pthread_mutex_unlock(&g_mu);
    {
        int all = 1;
        for (int i = 0; i < 2; i++) {
            read_resp(fds[i], &r);
            if (!strstr(r.buf ? r.buf : "", "id: 1\n")) all = 0;
            free(r.buf);
            close(fds[i]);
        }
        CHECK("waiting streams resume and end on producer EOF", all);
    }
    join_producers();
    fetch(s.port, "GET", "/sse?n=2", NULL, NULL, 0, &r);
    expected_events(buf, sizeof buf, 2);
    CHECK("slot back after streams ended", r.status == 200 && body_is(&r, buf));
    free(r.buf);
    join_producers();
    CHECK("idle/cap: no fd left", fds_settle(base, 2000) == base);
    /* Stop with two live streams: run returns at once, producers see EPIPE. */
    snprintf(hdr, sizeof hdr, "GET /sse?mode=forever&delay=30 HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", s.port);
    for (int i = 0; i < 2; i++) {
        fds[i] = lo_connect(s.port, 0);
        send_str(fds[i], hdr);
        recv(fds[i], buf, sizeof buf, 0);
    }
    msleep(100);
    CHECK("stop with live streams is immediate", srv_stop(&s) == 0 && s.stopped_in < 500);
    {
        int all = 1;
        for (int i = 0; i < 2; i++) {
            read_resp(fds[i], &r); /* EOF */
            free(r.buf);
            close(fds[i]);
        }
        for (int i = 0; i < 2; i++)
            if (!wait_epipe(&g_prod[i], 2000)) all = 0;
        CHECK("producers see EPIPE after stop", all);
    }
    join_producers();
}

static void test_disabled(void)
{
    server s;
    hres r;
    if (srv_start(&s, 0, 0, 0, 0, 0) != 0) {
        CHECK("disabled: server start", 0);
        return;
    }
    fetch(s.port, "POST", "/x", NULL, NULL, 0, &r);
    CHECK("no write_handler: POST 405 + Allow: GET, HEAD", r.status == 405 && has(&r, "\r\nAllow: GET, HEAD\r\n"));
    free(r.buf);
    fetch(s.port, "PUT", "/x", "Content-Length: 5\r\n", "hello", 5, &r);
    CHECK("no write_handler: body 400", r.status == 400);
    free(r.buf);
    fetch(s.port, "PROPFIND", "/x", NULL, NULL, 0, &r);
    CHECK("no write_handler: PROPFIND 405", r.status == 405);
    free(r.buf);
    fetch(s.port, "OPTIONS", "/x", NULL, NULL, 0, &r);
    CHECK("no write_handler: OPTIONS 405 + Allow: GET, HEAD", r.status == 405 && has(&r, "\r\nAllow: GET, HEAD\r\n"));
    free(r.buf);
    CHECK("disabled: clean stop", srv_stop(&s) == 0);
    {
        ok_config cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.write_handler = w_handler;
        cfg.max_upload = (size_t)OK_MAX_UPLOAD + 1;
        errno = 0;
        CHECK("max_upload above OK_MAX_UPLOAD: EINVAL", ok_app_open(&cfg) == NULL && errno == EINVAL);
        cfg.max_upload = SIZE_MAX;
        errno = 0;
        CHECK("max_upload SIZE_MAX: EINVAL", ok_app_open(&cfg) == NULL && errno == EINVAL);
        cfg.write_handler = NULL;
        cfg.max_upload = (size_t)OK_MAX_UPLOAD + 1;
        errno = 0;
        CHECK("max_upload above OK_MAX_UPLOAD without write_handler: EINVAL",
              ok_app_open(&cfg) == NULL && errno == EINVAL);
        cfg.write_handler = w_handler;
        cfg.max_upload = (size_t)OK_MAX_UPLOAD;
        {
            ok_app *a = ok_app_open(&cfg);
            CHECK("max_upload == OK_MAX_UPLOAD opens cleanly", a != NULL);
            ok_app_free(a);
        }
    }
}

/* Large (>1 GiB up to 1 TiB on 64-bit) upload caps, overflow/chunked guards,
 * Expect: 100-continue, spool ENOSPC/EFBIG cleanup, disconnect cleanup and
 * progress timeout — all without allocating or writing gigabytes. */
static void test_large_upload_limits(unsigned workers)
{
    server s;
    hres r;
    char name[200], hdr[512], buf[64];
    const char *mode = workers ? "workers" : "inline";
    int c0, base, fd;
    ssize_t n;
    const unsigned long long cap = (unsigned long long)OK_MAX_UPLOAD;
    const unsigned long long decl_ok = cap > (2ULL << 30) ? (2ULL << 30) : (64ULL << 20);
#define T(what) (snprintf(name, sizeof name, "%s large: %s", mode, what), name)

    /* 1. Default 32 MiB cap still enforced when max_upload == 0. */
    if (!workers) {
        CHECK("upload limit macros match platform",
              OK_DEFAULT_MAX_UPLOAD == 33554432 &&
                  (SIZE_MAX >= 1099511627776ULL ? OK_MAX_UPLOAD == 1099511627776ULL
                                                : OK_MAX_UPLOAD == 1073741824UL));
        if (srv_start(&s, 0, 1, 0, 2000, 0) != 0) {
            CHECK(T("default cap server start"), 0);
            return;
        }
        base = count_fds();
        c0 = calls();
        snprintf(hdr, sizeof hdr, "Expect: 100-continue\r\nContent-Length: %llu\r\n",
                 (unsigned long long)OK_DEFAULT_MAX_UPLOAD + 1ULL);
        fetch(s.port, "PUT", "/over-def", hdr, NULL, 0, &r);
        CHECK(T("default 32 MiB+1 + Expect -> 413 without 100"),
              r.status == 413 && strncmp(r.buf, "HTTP/1.1 413 ", 13) == 0);
        free(r.buf);
        fetch(s.port, "PUT", "/over-def-2g", "Expect: 100-continue\r\nContent-Length: 2147483648\r\n", NULL, 0, &r);
        CHECK(T("default 2 GiB -> 413 without 100"), r.status == 413 && strncmp(r.buf, "HTTP/1.1 413 ", 13) == 0);
        free(r.buf);
        fetch(s.port, "PUT", "/over-def-chunk", "Transfer-Encoding: chunked\r\n", "2000001\r\n", 9, &r);
        CHECK(T("default chunked 32 MiB+1 -> 413"), r.status == 413);
        free(r.buf);
        CHECK(T("default cap rejections never ran handler or leaked fds"),
              calls() == c0 && fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);
        CHECK(T("default cap server stop"), srv_stop(&s) == 0);
    }

    /* 2. Configured max_upload == OK_MAX_UPLOAD (1 TiB on 64-bit). */
    if (srv_start(&s, workers, 1, (size_t)OK_MAX_UPLOAD, 500, 0) != 0) {
        CHECK(T("OK_MAX_UPLOAD server start"), 0);
        return;
    }
    base = count_fds();
    c0 = calls();

    /* Normal small upload still succeeds byte-exact on a 1 TiB-capped server. */
    fetch(s.port, "PUT", "/small", "Content-Length: 1024\r\n", g_data, 1024, &r);
    CHECK(T("small PUT succeeds on OK_MAX_UPLOAD server"), echo_ok(&r, "PUT", "/small", g_data, 1024));
    free(r.buf);
    c0 = calls();

    /* Declared cap+1 + Expect: refused at once with 413, no 100 Continue. */
    snprintf(hdr, sizeof hdr, "Expect: 100-continue\r\nContent-Length: %llu\r\n", cap + 1ULL);
    fetch(s.port, "PUT", "/over-cap", hdr, NULL, 0, &r);
    CHECK(T("declared cap+1 + Expect -> 413 without 100"),
          r.status == 413 && strncmp(r.buf, "HTTP/1.1 413 ", 13) == 0);
    free(r.buf);
    fetch(s.port, "PUT", "/over-19d", "Content-Length: 9999999999999999999\r\n", NULL, 0, &r);
    CHECK(T("19-digit Content-Length -> 413"), r.status == 413);
    free(r.buf);

    /* Declared >1 GiB (2 GiB) + Expect: gets 100 Continue, spools prefix, half-close -> 400 + cleanup. */
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr,
             "PUT /decl-2g HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nExpect: 100-continue\r\nContent-Length: %llu\r\n\r\n",
             s.port, decl_ok);
    send_str(fd, hdr);
    n = recv(fd, buf, 25, MSG_WAITALL);
    CHECK(T("declared >1 GiB + Expect gets 100 Continue"),
          n == 25 && memcmp(buf, "HTTP/1.1 100 Continue\r\n\r\n", 25) == 0);
    send_all(fd, g_data, 65536);
    shutdown(fd, SHUT_WR);
    read_resp(fd, &r);
    CHECK(T("declared >1 GiB half-close -> 400 (no handler)"), r.status == 400 && calls() == c0);
    free(r.buf);
    close(fd);
    CHECK(T("declared >1 GiB half-close cleans spool + fd"),
          fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);

    /* Declared exact OK_MAX_UPLOAD (1 TiB on 64-bit) + Expect + RST abort -> clean recovery. */
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr,
             "PUT /decl-cap HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nExpect: 100-continue\r\nContent-Length: %llu\r\n\r\n",
             s.port, cap);
    send_str(fd, hdr);
    n = recv(fd, buf, 25, MSG_WAITALL);
    CHECK(T("declared OK_MAX_UPLOAD + Expect gets 100 Continue"),
          n == 25 && memcmp(buf, "HTTP/1.1 100 Continue\r\n\r\n", 25) == 0);
    send_all(fd, g_data, 65536);
    {
        struct linger lg = { 1, 0 };
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
    }
    close(fd);
    fetch(s.port, "GET", "/ping", NULL, NULL, 0, &r);
    CHECK(T("aborted OK_MAX_UPLOAD upload: server healthy, no handler, spool cleaned"),
          r.status == 200 && calls() == c0 && fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);
    free(r.buf);

    /* Chunked >1 GiB, cap+1, 16-digit overflow, 17-digit 400, and cumulative overflow. */
    {
        char csz[48];
        snprintf(csz, sizeof csz, "%llx\r\n", cap + 1ULL);
        fetch(s.port, "PUT", "/chk-over", "Transfer-Encoding: chunked\r\n", csz, strlen(csz), &r);
        CHECK(T("chunked single chunk cap+1 -> 413"), r.status == 413);
        free(r.buf);
        fetch(s.port, "PUT", "/chk-16f", "Transfer-Encoding: chunked\r\n", "FFFFFFFFFFFFFFFF\r\n", 18, &r);
        CHECK(T("chunked FFFFFFFFFFFFFFFF -> 413 (no overflow)"), r.status == 413);
        free(r.buf);
        fetch(s.port, "PUT", "/chk-17d", "Transfer-Encoding: chunked\r\n", "00000000000000001\r\n", 19, &r);
        CHECK(T("chunked 17 hex digits -> 400"), r.status == 400);
        free(r.buf);
        /* Cumulative: 4096 bytes + chunk of size `cap` exceeds `cap` -> 413 on size line. */
        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr,
                 "PUT /chk-cum HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nTransfer-Encoding: chunked\r\n\r\n1000\r\n",
                 s.port);
        send_str(fd, hdr);
        send_all(fd, g_data, 4096);
        snprintf(csz, sizeof csz, "\r\n%llx\r\n", cap);
        send_str(fd, csz);
        read_resp(fd, &r);
        CHECK(T("chunked cumulative past OK_MAX_UPLOAD -> 413"), r.status == 413);
        free(r.buf);
        close(fd);
        /* Single chunk >1 GiB (or 64 MiB on 32-bit): accepted past size line, half-close -> 400. */
        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr,
                 "PUT /chk-2g HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nTransfer-Encoding: chunked\r\n\r\n%llx\r\n",
                 s.port, decl_ok);
        send_str(fd, hdr);
        send_all(fd, g_data, 65536);
        shutdown(fd, SHUT_WR);
        read_resp(fd, &r);
        CHECK(T("chunked >1 GiB single chunk accepted, truncated -> 400"), r.status == 400);
        free(r.buf);
        close(fd);
        CHECK(T("chunked >1 GiB cases: no handler, no fd/spool leak"),
              calls() == c0 && fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);
    }

    /* Progress timeout on >1 GiB server (timeout_ms = 500):
     * (a) steady chunked upload outlasting timeout_ms succeeds;
     * (b) declared >1 GiB steady upload stays alive past timeout_ms (400 on EOF, not 408);
     * (c) declared >1 GiB trickling upload cut with 408 and cleaned up. */
    if (!workers) {
        long long t0;
        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr,
                 "PUT /steady-chk HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nTransfer-Encoding: chunked\r\n\r\n", s.port);
        send_str(fd, hdr);
        t0 = now_ms();
        for (int i = 0; i < 4; i++) {
            send_str(fd, "11800\r\n"); /* 70 KiB */
            send_all(fd, g_data + (size_t)i * 71680, 71680);
            send_str(fd, "\r\n");
            if (i < 3) msleep(300);
        }
        send_str(fd, "0\r\n\r\n");
        read_resp(fd, &r);
        CHECK(T("steady chunked upload outlasting timeout_ms succeeds"),
              now_ms() - t0 >= 850 && echo_ok(&r, "PUT", "/steady-chk", g_data, 4 * 71680));
        free(r.buf);
        close(fd);
        c0 = calls();

        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr, "PUT /long-cl HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nContent-Length: %llu\r\n\r\n",
                 s.port, decl_ok);
        send_str(fd, hdr);
        t0 = now_ms();
        for (int i = 0; i < 3; i++) {
            send_all(fd, g_data + (size_t)i * 71680, 71680);
            msleep(300);
        }
        shutdown(fd, SHUT_WR);
        read_resp(fd, &r);
        CHECK(T("declared >1 GiB steady progress stays alive past timeout_ms (400 on EOF, not 408)"),
              now_ms() - t0 >= 850 && r.status == 400 && calls() == c0);
        free(r.buf);
        close(fd);

        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr, "PUT /stall-cl HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nContent-Length: %llu\r\n\r\n",
                 s.port, decl_ok);
        send_str(fd, hdr);
        send_all(fd, g_data, 1024);
        read_resp(fd, &r);
        CHECK(T("declared >1 GiB stalled upload cut with 408"), r.status == 408 && calls() == c0);
        free(r.buf);
        close(fd);
        CHECK(T("progress timeout cases clean spool + fd"),
              fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);
    }

    /* Spool ENOSPC and EFBIG mid-upload (CL and chunked): 507 + immediate cleanup. */
    atomic_store(&g_fi_write_allow, 65536);
    atomic_store(&g_fi_write_err, ENOSPC);
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr, "PUT /enospc-cl HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nContent-Length: %llu\r\n\r\n",
             s.port, decl_ok);
    send_str(fd, hdr);
    send_all(fd, g_data, 131072);
    read_resp(fd, &r);
    atomic_store(&g_fi_write_err, 0);
    CHECK(T("spool ENOSPC mid-CL upload -> 507"),
          r.status == 507 && body_is(&r, "{\"error\":\"insufficient storage\"}") && calls() == c0);
    free(r.buf);
    close(fd);
    CHECK(T("spool ENOSPC mid-CL cleans spool + fd"),
          fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);

    atomic_store(&g_fi_write_allow, 32768);
    atomic_store(&g_fi_write_err, ENOSPC);
    fd = lo_connect(s.port, 0);
    snprintf(hdr, sizeof hdr,
             "PUT /enospc-chk HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nTransfer-Encoding: chunked\r\n\r\n%llx\r\n",
             s.port, decl_ok);
    send_str(fd, hdr);
    send_all(fd, g_data, 131072);
    read_resp(fd, &r);
    atomic_store(&g_fi_write_err, 0);
    CHECK(T("spool ENOSPC mid-chunked upload -> 507"),
          r.status == 507 && body_is(&r, "{\"error\":\"insufficient storage\"}") && calls() == c0);
    free(r.buf);
    close(fd);

    atomic_store(&g_fi_write_allow, 0);
    atomic_store(&g_fi_write_err, EFBIG);
    fetch(s.port, "PUT", "/efbig", "Content-Length: 4096\r\n", g_data, 4096, &r);
    atomic_store(&g_fi_write_err, 0);
    CHECK(T("spool EFBIG -> 507"),
          r.status == 507 && body_is(&r, "{\"error\":\"insufficient storage\"}") && calls() == c0);
    free(r.buf);
    CHECK(T("spool ENOSPC/EFBIG cleans spool + fd"),
          fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);

    /* Recovery after ENOSPC/EFBIG: subsequent upload works normally. */
    fetch(s.port, "PUT", "/after-507", "Content-Length: 2048\r\n", g_data, 2048, &r);
    CHECK(T("upload succeeds after ENOSPC/EFBIG"), echo_ok(&r, "PUT", "/after-507", g_data, 2048));
    free(r.buf);

    CHECK(T("clean stop"), srv_stop(&s) == 0);

    /* 3. Mid-range >1 GiB configured cap (5 GiB on 64-bit) enforced accurately. */
#if defined(SIZE_MAX) && SIZE_MAX >= 1099511627776ULL
    if (!workers) {
        const size_t five_gib = (size_t)5ULL << 30;
        if (srv_start(&s, 0, 1, five_gib, 2000, 0) != 0) {
            CHECK(T("5 GiB server start"), 0);
            return;
        }
        base = count_fds();
        c0 = calls();
        snprintf(hdr, sizeof hdr, "Expect: 100-continue\r\nContent-Length: %llu\r\n",
                 (unsigned long long)five_gib + 1ULL);
        fetch(s.port, "PUT", "/over-5g", hdr, NULL, 0, &r);
        CHECK(T("configured 5 GiB: 5 GiB+1 + Expect -> 413 without 100"),
              r.status == 413 && strncmp(r.buf, "HTTP/1.1 413 ", 13) == 0);
        free(r.buf);
        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr,
                 "PUT /at-5g HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nExpect: 100-continue\r\nContent-Length: %llu\r\n\r\n",
                 s.port, (unsigned long long)five_gib);
        send_str(fd, hdr);
        n = recv(fd, buf, 25, MSG_WAITALL);
        CHECK(T("configured 5 GiB: exact 5 GiB + Expect -> 100 Continue"),
              n == 25 && memcmp(buf, "HTTP/1.1 100 Continue\r\n\r\n", 25) == 0);
        shutdown(fd, SHUT_WR);
        read_resp(fd, &r);
        close(fd);
        CHECK(T("configured 5 GiB: empty EOF -> 400 + cleanup"),
              r.status == 400 && calls() == c0 && fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);
        free(r.buf);
        CHECK(T("5 GiB server stop"), srv_stop(&s) == 0);
    }
#endif
#undef T
}

/* Transport optimization regression tests:
 * - TCP_NODELAY set on accepted sockets;
 * - small/boundary file coalescing around c->out capacity + Range;
 * - file shrink mid-download (small coalesced, sendfile, and pread fallback);
 * - sendfile EINVAL/ENOSYS fallback + no-read-after-drain on fallback;
 * - SIGPIPE (with SIG_DFL) suppressed on client RST mid-sendfile;
 * - tiny-chunk coalescing across OK_IO_BUF, pipelined tail bytes, ENOSPC mid-coalesce;
 * - concurrent upload + download + /ping fairness. */
typedef struct fair_dl_arg {
    unsigned port;
    int ok;
} fair_dl_arg;

static void *fair_dl_thread(void *arg)
{
    fair_dl_arg *a = arg;
    hres r;
    fetch(a->port, "GET", "/file", NULL, NULL, 0, &r);
    a->ok = r.status == 200 && r.body_len == MAIN_SIZE && memcmp(r.body, g_data, MAIN_SIZE) == 0;
    free(r.buf);
    return NULL;
}

#if defined(__linux__)
typedef struct sigpipe_srv_arg {
    ok_app *app;
    int pre_pending;
    int post_pending;
    int rc;
} sigpipe_srv_arg;

static void *sigpipe_srv_main(void *arg)
{
    sigpipe_srv_arg *a = arg;
    sigset_t pipe_set, old, pend;
    struct timespec zero = { 0, 0 };
    t_server = 1;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, &old);
    if (a->pre_pending) (void)pthread_kill(pthread_self(), SIGPIPE);
    a->rc = ok_app_run(a->app);
    sigemptyset(&pend);
    sigpending(&pend);
    a->post_pending = sigismember(&pend, SIGPIPE) == 1;
    if (a->post_pending)
        while (sigtimedwait(&pipe_set, NULL, &zero) < 0 && errno == EINTR) {}
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    return NULL;
}
#endif

static void test_transport_optimizations(void)
{
    server s;
    hres r;
    int base;

    atomic_store(&g_fi_nodelay_calls, 0);
    atomic_store(&g_fi_sendfile_calls, 0);
    atomic_store(&g_fi_sendfile_err, 0);
    atomic_store(&g_fi_sendfile_partial_pipe, 0);

    if (srv_start(&s, 2, 1, 0, 2000, 32) != 0) {
        CHECK("opt: server start", 0);
        return;
    }
    base = count_fds();

    /* 1. TCP_NODELAY enabled on accepted sockets. */
    fetch(s.port, "GET", "/ping", NULL, NULL, 0, &r);
    {
        int nodelay_ok = 1;
#ifdef TCP_NODELAY
        nodelay_ok = atomic_load(&g_fi_nodelay_calls) > 0;
#endif
        CHECK("opt: ping ok + TCP_NODELAY set on accepted socket", r.status == 200 && nodelay_ok);
    }
    free(r.buf);

    /* 2. Small and boundary files around c->out coalescing threshold (~25 KiB). */
    {
        static const size_t sizes[] = { 1, 13, 4096, 16384, 24000, 25000, 25400, 25728, 26000, 32768, 300000 };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(sizes); i++) {
            char target[64];
            snprintf(target, sizeof target, "/file-var?sz=%zu", sizes[i]);
            fetch(s.port, "GET", target, NULL, NULL, 0, &r);
            if (r.status != 200 || r.body_len != sizes[i] || memcmp(r.body, g_data, sizes[i]) != 0) {
                all = 0;
                printf("# file-var sz=%zu -> status=%d len=%zu\n", sizes[i], r.status, r.body_len);
            }
            free(r.buf);
        }
        CHECK("opt: small & boundary file sizes (1B..300KiB) byte-exact", all);
#if defined(__linux__)
        CHECK("opt: Linux sendfile used for large file replies", atomic_load(&g_fi_sendfile_calls) > 0);
#endif
    }

    /* 3. File shrinks before/during send (small coalesced + large sendfile). */
    fetch(s.port, "GET", "/file-var?sz=8192&shrink=1024", NULL, NULL, 0, &r);
    CHECK("opt: shrunk small coalesced file closes early (short body)", r.body_len < 8192);
    free(r.buf);
    fetch(s.port, "GET", "/file-var?sz=300000&shrink=4096", NULL, NULL, 0, &r);
    CHECK("opt: shrunk large file closes early (short body)", r.body_len < 300000);
    free(r.buf);

    /* 4. sendfile fallback (EINVAL and ENOSYS) -> portable pread+send path byte-exact + shrink. */
#if defined(__linux__)
    {
        int fb_ok = 1;
        atomic_store(&g_fi_sendfile_err, EINVAL);
        fetch(s.port, "GET", "/file", NULL, NULL, 0, &r);
        if (r.status != 200 || r.body_len != MAIN_SIZE || memcmp(r.body, g_data, MAIN_SIZE) != 0) fb_ok = 0;
        free(r.buf);
        fetch(s.port, "GET", "/file", "Range: bytes=1000-200999\r\n", NULL, 0, &r);
        if (r.status != 206 || r.body_len != 200000 || memcmp(r.body, g_data + 1000, 200000) != 0) fb_ok = 0;
        free(r.buf);
        atomic_store(&g_fi_sendfile_err, ENOSYS);
        fetch(s.port, "GET", "/file-var?sz=300000", NULL, NULL, 0, &r);
        if (r.status != 200 || r.body_len != 300000 || memcmp(r.body, g_data, 300000) != 0) fb_ok = 0;
        free(r.buf);
        fetch(s.port, "GET", "/file-var?sz=300000&shrink=4096", NULL, NULL, 0, &r);
        if (r.body_len >= 300000) fb_ok = 0;
        free(r.buf);
        atomic_store(&g_fi_sendfile_err, EOPNOTSUPP);
        fetch(s.port, "GET", "/file-var?sz=300000", NULL, NULL, 0, &r);
        if (r.status != 200 || r.body_len != 300000 || memcmp(r.body, g_data, 300000) != 0) fb_ok = 0;
        free(r.buf);
        atomic_store(&g_fi_sendfile_err, 0);
        CHECK("opt: sendfile EINVAL/ENOSYS/EOPNOTSUPP fallback byte-exact + shrink", fb_ok);
    }
#endif

    /* 5. Chunked coalescing stress: thousands of tiny/mixed chunks crossing OK_IO_BUF
     *    multiple times, plus pipelined trailing bytes and ENOSPC mid-coalesce. */
    {
        static const size_t tiny[] = { 1, 3, 7, 13, 64, 257, 1024, 4096, 65537 };
        size_t total = 1200000, clen = 0;
        char *enc = chunked(g_data, total, tiny, OK_COUNTOF(tiny), &clen);
        char *with_trail = malloc(clen + 32);
        memcpy(with_trail, enc, clen);
        memcpy(with_trail + clen, "GET /ignored HTTP/1.1\r\n\r\n", 25);
        fetch(s.port, "PUT", "/tiny-chk", "Transfer-Encoding: chunked\r\n", with_trail, clen + 25, &r);
        CHECK("opt: tiny-chunk coalescing (>1 MiB, pipelined tail) byte-exact",
              echo_ok(&r, "PUT", "/tiny-chk", g_data, total));
        free(r.buf);
        free(with_trail);
        free(enc);

        /* Content-Length upload with pipelined trailing bytes (head+body+tail coalesced). */
        {
            char *clbuf = malloc(10000 + 32);
            memcpy(clbuf, g_data, 10000);
            memcpy(clbuf + 10000, "GET /ignored HTTP/1.1\r\n\r\n", 25);
            fetch(s.port, "PUT", "/cl-trail", "Content-Length: 10000\r\n", clbuf, 10025, &r);
            CHECK("opt: Content-Length upload with pipelined tail byte-exact",
                  echo_ok(&r, "PUT", "/cl-trail", g_data, 10000));
            free(r.buf);
            free(clbuf);
        }

        /* ENOSPC mid-coalesced tiny-chunk upload -> 507 + clean spool. */
        {
            static const size_t s128[] = { 128 };
            size_t elen = 0;
            char *e2 = chunked(g_data, 200000, s128, 1, &elen);
            atomic_store(&g_fi_write_allow, 32768);
            atomic_store(&g_fi_write_err, ENOSPC);
            fetch(s.port, "PUT", "/tiny-enospc", "Transfer-Encoding: chunked\r\n", e2, elen, &r);
            atomic_store(&g_fi_write_err, 0);
            CHECK("opt: ENOSPC mid-coalesced tiny-chunk upload -> 507", r.status == 507);
            free(r.buf);
            free(e2);
        }
    }

    /* 6. SIGPIPE with SIG_DFL: abrupt client disconnect mid-sendfile must not kill
     *    the process or leave SIGPIPE pending on the loop thread. */
    {
        char hdr[256], buf[16384];
        int fd;
        struct linger lg = { 1, 0 };
        signal(SIGPIPE, SIG_DFL);
        fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr, "GET /file?w=big HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", s.port);
        send_str(fd, hdr);
        (void)recv(fd, buf, sizeof buf, 0);
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
        close(fd);
        msleep(50);
        fetch(s.port, "GET", "/ping", NULL, NULL, 0, &r);
        signal(SIGPIPE, SIG_IGN);
        CHECK("opt: client RST mid-sendfile with SIGPIPE=SIG_DFL survives cleanly", r.status == 200);
        free(r.buf);

#if defined(__linux__)
        /* Partial positive sendfile queueing SIGPIPE must also be consumed with SIG_DFL. */
        signal(SIGPIPE, SIG_DFL);
        atomic_store(&g_fi_sendfile_partial_pipe, 1);
        fetch(s.port, "GET", "/file", NULL, NULL, 0, &r);
        signal(SIGPIPE, SIG_IGN);
        CHECK("opt: partial positive sendfile queueing SIGPIPE with SIG_DFL survives & completes",
              r.status == 200 && r.body_len == MAIN_SIZE && memcmp(r.body, g_data, MAIN_SIZE) == 0);
        free(r.buf);

        /* With SIGPIPE already blocked on the loop thread, consume newly generated
         * SIGPIPE (pre_pending=0) while preserving any prior pending SIGPIPE (pre_pending=1). */
        for (int pre = 0; pre <= 1; pre++) {
            ok_config cfg;
            sigpipe_srv_arg sa;
            pthread_t th;
            int ok_dl;
            memset(&cfg, 0, sizeof cfg);
            cfg.routes = routes;
            cfg.route_count = OK_COUNTOF(routes);
            cfg.timeout_ms = 2000;
            sa.app = ok_app_open(&cfg);
            sa.pre_pending = pre;
            sa.post_pending = -1;
            sa.rc = -1;
            if (!sa.app || pthread_create(&th, NULL, sigpipe_srv_main, &sa) != 0) {
                if (sa.app) ok_app_free(sa.app);
                CHECK(pre ? "opt: prior pending SIGPIPE preserved" : "opt: new SIGPIPE consumed when blocked", 0);
                continue;
            }
            atomic_store(&g_fi_sendfile_partial_pipe, 1);
            fetch(ok_app_port(sa.app), "GET", "/file", NULL, NULL, 0, &r);
            ok_dl = r.status == 200 && r.body_len == MAIN_SIZE && memcmp(r.body, g_data, MAIN_SIZE) == 0;
            free(r.buf);
            ok_app_stop(sa.app);
            pthread_join(th, NULL);
            ok_app_free(sa.app);
            CHECK(pre ? "opt: prior pending SIGPIPE preserved across partial sendfile"
                      : "opt: newly generated SIGPIPE consumed when already blocked",
                  ok_dl && sa.rc == 0 && sa.post_pending == pre);
        }
#endif
    }

    /* 6b. Sparse >4 GiB file tail ranges across the exact 4 GiB boundary (without full transfer). */
    if (sizeof(off_t) >= 8) {
        const long long four_gib = 4294967296LL; /* exact 1ULL << 32 */
        const size_t pre_len = 4096, post_len = 40960;
        const long long total_sz = four_gib + (long long)post_len;
        const size_t span_len = pre_len + post_len;
        struct stat st;
        int fd, made = 0;
        snprintf(g_sparse_path, sizeof g_sparse_path, "%s/sparse4g.bin", g_dir);
        fd = open(g_sparse_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            size_t off = 0;
            while (off < span_len) {
                ssize_t w = pwrite(fd, g_data + off, span_len - off,
                                   (off_t)(four_gib - (long long)pre_len + (long long)off));
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) break;
                off += (size_t)w;
            }
            if (off == span_len && fstat(fd, &st) == 0 && (long long)st.st_size == total_sz) made = 1;
            close(fd);
        }
        CHECK("opt: sparse >4 GiB file created", made);
        if (made) {
            char rhdr[128], cr[128], cl[64];

            /* HEAD without Range reports exact >4 GiB Content-Length, no body transferred. */
            snprintf(cl, sizeof cl, "\r\nContent-Length: %lld\r\n", total_sz);
            fetch(s.port, "HEAD", "/file-sparse", NULL, NULL, 0, &r);
            CHECK("opt: HEAD sparse >4 GiB reports exact Content-Length",
                  r.status == 200 && has(&r, cl) && r.body_len == 0);
            free(r.buf);

            /* Small coalesced range straddling exact 4 GiB boundary (4GiB-6 .. 4GiB+9). */
            snprintf(rhdr, sizeof rhdr, "Range: bytes=%lld-%lld\r\n", four_gib - 6, four_gib + 9);
            snprintf(cr, sizeof cr, "\r\nContent-Range: bytes %lld-%lld/%lld\r\n",
                     four_gib - 6, four_gib + 9, total_sz);
            fetch(s.port, "GET", "/file-sparse", rhdr, NULL, 0, &r);
            CHECK("opt: sparse >4 GiB small coalesced range across exact 4 GiB boundary",
                  r.status == 206 && has(&r, cr) && r.body_len == 16 &&
                      memcmp(r.body, g_data + pre_len - 6, 16) == 0);
            free(r.buf);

            /* Large (> c->out) range starting at exact 4 GiB boundary (exercises sendfile on Linux). */
            snprintf(rhdr, sizeof rhdr, "Range: bytes=%lld-\r\n", four_gib);
            snprintf(cr, sizeof cr, "\r\nContent-Range: bytes %lld-%lld/%lld\r\n",
                     four_gib, total_sz - 1, total_sz);
            fetch(s.port, "GET", "/file-sparse", rhdr, NULL, 0, &r);
            CHECK("opt: sparse >4 GiB tail range starting at exact 4 GiB boundary",
                  r.status == 206 && has(&r, cr) && r.body_len == post_len &&
                      memcmp(r.body, g_data + pre_len, post_len) == 0);
            free(r.buf);

            /* Large range straddling exact 4 GiB boundary (4GiB-4096 .. EOF). */
            snprintf(rhdr, sizeof rhdr, "Range: bytes=%lld-%lld\r\n",
                     four_gib - (long long)pre_len, total_sz - 1);
            snprintf(cr, sizeof cr, "\r\nContent-Range: bytes %lld-%lld/%lld\r\n",
                     four_gib - (long long)pre_len, total_sz - 1, total_sz);
            fetch(s.port, "GET", "/file-sparse", rhdr, NULL, 0, &r);
            CHECK("opt: sparse >4 GiB large range straddling exact 4 GiB boundary",
                  r.status == 206 && has(&r, cr) && r.body_len == span_len &&
                      memcmp(r.body, g_data, span_len) == 0);
            free(r.buf);

            /* Suffix range strictly above 4 GiB boundary (-32768). */
            snprintf(cr, sizeof cr, "\r\nContent-Range: bytes %lld-%lld/%lld\r\n",
                     total_sz - 32768, total_sz - 1, total_sz);
            fetch(s.port, "GET", "/file-sparse", "Range: bytes=-32768\r\n", NULL, 0, &r);
            CHECK("opt: sparse >4 GiB suffix range above 4 GiB boundary",
                  r.status == 206 && has(&r, cr) && r.body_len == 32768 &&
                      memcmp(r.body, g_data + span_len - 32768, 32768) == 0);
            free(r.buf);

#if defined(__linux__)
            /* Portable pread+send fallback (EOPNOTSUPP) at exact 4 GiB boundary. */
            atomic_store(&g_fi_sendfile_err, EOPNOTSUPP);
            snprintf(rhdr, sizeof rhdr, "Range: bytes=%lld-\r\n", four_gib);
            snprintf(cr, sizeof cr, "\r\nContent-Range: bytes %lld-%lld/%lld\r\n",
                     four_gib, total_sz - 1, total_sz);
            fetch(s.port, "GET", "/file-sparse", rhdr, NULL, 0, &r);
            atomic_store(&g_fi_sendfile_err, 0);
            CHECK("opt: sparse >4 GiB tail range at exact 4 GiB via EOPNOTSUPP pread fallback",
                  r.status == 206 && has(&r, cr) && r.body_len == post_len &&
                      memcmp(r.body, g_data + pre_len, post_len) == 0);
            free(r.buf);
#endif

            /* 416 at exact EOF > 4 GiB. */
            snprintf(rhdr, sizeof rhdr, "Range: bytes=%lld-\r\n", total_sz);
            snprintf(cr, sizeof cr, "\r\nContent-Range: bytes */%lld\r\n", total_sz);
            fetch(s.port, "GET", "/file-sparse", rhdr, NULL, 0, &r);
            CHECK("opt: sparse >4 GiB exact EOF range -> 416",
                  r.status == 416 && has(&r, cr));
            free(r.buf);
        }
        unlink(g_sparse_path);
        g_sparse_path[0] = '\0';
    }

    /* 7. Concurrent uploads + downloads + /ping fairness. */
    {
        pthread_t up_th[4], dl_th[4];
        up_arg ua[4];
        fair_dl_arg da[4];
        int all_up = 1, all_dl = 1, pings_ok = 1;
        for (int i = 0; i < 4; i++) {
            ua[i].port = s.port, ua[i].idx = i, ua[i].ok = 0;
            da[i].port = s.port, da[i].ok = 0;
            pthread_create(&up_th[i], NULL, upload_thread, &ua[i]);
            pthread_create(&dl_th[i], NULL, fair_dl_thread, &da[i]);
        }
        for (int i = 0; i < 12; i++) {
            long long t0 = now_ms();
            fetch(s.port, "GET", "/ping", NULL, NULL, 0, &r);
            if (r.status != 200 || now_ms() - t0 > 500) pings_ok = 0;
            free(r.buf);
        }
        for (int i = 0; i < 4; i++) {
            pthread_join(up_th[i], NULL);
            pthread_join(dl_th[i], NULL);
            all_up &= ua[i].ok;
            all_dl &= da[i].ok;
        }
        CHECK("opt: concurrent 4 uploads + 4 downloads byte-exact & /ping fair", all_up && all_dl && pings_ok);
    }

    CHECK("opt: no fd or spool leak", fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);
    CHECK("opt: clean stop", srv_stop(&s) == 0);

    /* 8. Verify no-read-after-drain also holds on the portable pread+send fallback path. */
#if defined(__linux__)
    atomic_store(&g_fi_sendfile_err, EINVAL);
    test_download_no_read_after_drain();
    atomic_store(&g_fi_sendfile_err, 0);
#endif
}

int main(void)
{
    char tmpl[] = "/tmp/oktransfer.XXXXXX";
    int base_fds;
    fi_init();
    signal(SIGPIPE, SIG_IGN); /* producers must expect EPIPE, see docs/host.md */
    make_data();
    if (!mkdtemp(tmpl)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(g_dir, sizeof g_dir, "%s", tmpl);
    snprintf(g_main_path, sizeof g_main_path, "%s/main.bin", g_dir);
    snprintf(g_big_path, sizeof g_big_path, "%s/big.bin", g_dir);
    snprintf(g_empty_path, sizeof g_empty_path, "%s/empty.bin", g_dir);
    if (write_file(g_main_path, g_data, MAIN_SIZE) || write_file(g_big_path, g_data, BIG_SIZE) ||
        write_file(g_empty_path, g_data, 0)) {
        perror("write test files");
        return 1;
    }
    snprintf(g_spool, sizeof g_spool, "%s/spool", g_dir);
    mkdir(g_spool, 0700);
    setenv("TMPDIR", g_spool, 1); /* uploads spool here; it must stay empty */
    base_fds = count_fds();

    test_parse_unit();
    test_setters_unit();
    test_disabled();
    test_uploads(0);
    test_uploads(2);
    test_large_upload_limits(0);
    test_large_upload_limits(2);
    test_concurrent_uploads();
    test_slow_uploads();
    test_spool_unlink_fails();
    test_upload_after_inline_delay();
    test_downloads(0);
    test_downloads(2);
    test_download_cancel();
    test_download_no_read_after_drain();
    test_steady_readers();
    test_transport_optimizations();
    test_sse(0);
    test_sse(2);
    test_sse_idle_cap_stop();

    join_producers();
    CHECK("no fd leaked overall", count_fds() == base_fds);
    CHECK("no spool file left behind", dir_entries(g_spool) == 0);
    rmdir(g_spool);
    unlink(g_main_path);
    unlink(g_big_path);
    unlink(g_empty_path);
    rmdir(g_dir);
    free(g_data);
    printf("1..%d\n# %d passed, %d failed\n", g_run, g_run - g_fail, g_fail);
    return g_fail ? 1 : 0;
}
