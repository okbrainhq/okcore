/* Focused tests for ok_res_stream: fixed-length async streaming from pipe and
 * AF_UNIX socketpair, Content-Range/Accept-Ranges header validation, >4 GiB
 * framing & transfer, throughput (>1 Gbps), short/excess, HUP/busy-loop/leak
 * checks, timeouts, cancellation/backpressure, shutdown, and service listener.
 * Prints "ok N - name"; exit status 0 iff all pass. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* INADDR_LOOPBACK, F_SETNOSIGPIPE, MSG_NOSIGNAL */
#endif
#include <ok/ok.h>

#include "../src/ok_internal.h" /* white-box: ok_response, ok__head_ex, ok__res_reset */

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifdef MSG_NOSIGNAL
#define TEST_SEND_FLAGS MSG_NOSIGNAL
#else
#define TEST_SEND_FLAGS 0
#endif

#if !defined(OK_HAS_RES_STREAM) || OK_HAS_RES_STREAM != 1
#error "OK_HAS_RES_STREAM must be defined to 1"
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

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static double cpu_ms(void)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return (double)ru.ru_utime.tv_sec * 1000.0 + (double)ru.ru_utime.tv_usec / 1000.0 +
           (double)ru.ru_stime.tv_sec * 1000.0 + (double)ru.ru_stime.tv_usec / 1000.0;
}

static void msleep(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}

static int count_fds(void)
{
    int n = 0;
#if defined(__APPLE__)
    DIR *d = opendir("/dev/fd");
#else
    DIR *d = opendir("/proc/self/fd");
#endif
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d)) != NULL)
        if (e->d_name[0] != '.') n++;
    closedir(d);
    return n - 1; /* exclude opendir's own fd */
}

static int fds_settle(int want, int timeout_ms)
{
    long long end = now_ms() + timeout_ms;
    int n = count_fds();
    while (n != want && now_ms() < end) {
        msleep(10);
        n = count_fds();
    }
    return n;
}

/* ------------------------------------------------------------ HTTP client */

static int lo_connect(unsigned port, int rcvbuf)
{
    struct sockaddr_in sa;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
#ifdef SO_NOSIGPIPE
    {
        int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
#endif
    if (rcvbuf > 0) setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    struct timeval tv = { 15, 0 };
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

typedef struct hres {
    int status;
    char head[16384];
    size_t head_len;
    unsigned char *body;
    unsigned long long body_len;
    uint64_t body_hash; /* FNV-1a when discard_body == 1 */
} hres;

static uint64_t fnv_update(uint64_t h, const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* Read HTTP response; if store_body == 0, stream-hash body without buffering. */
static int read_resp_ex(int fd, hres *out, int store_body)
{
    unsigned char *scratch = malloc(262144);
    unsigned char *buf = NULL;
    size_t cap = 0, len = 0;
    int got_head = 0;
    memset(out, 0, sizeof *out);
    out->body_hash = 14695981039346656037ULL;
    if (!scratch) return -1;

    for (;;) {
        ssize_t n = recv(fd, scratch, 262144, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(scratch);
            free(buf);
            return -1;
        }
        if (n == 0) break;
        size_t off = 0;
        if (!got_head) {
            size_t avail = sizeof out->head - 1 - out->head_len;
            size_t take = (size_t)n < avail ? (size_t)n : avail;
            memcpy(out->head + out->head_len, scratch, take);
            out->head_len += take;
            out->head[out->head_len] = '\0';
            char *sep = strstr(out->head, "\r\n\r\n");
            if (!sep) {
                if (out->head_len == sizeof out->head - 1) {
                    free(scratch);
                    free(buf);
                    return -1;
                }
                continue;
            }
            size_t hlen = (size_t)(sep - out->head) + 4;
            size_t extra = out->head_len - hlen;
            got_head = 1;
            /* Process extra body bytes BEFORE NUL-terminating out->head[hlen]. */
            if (extra > 0) {
                const unsigned char *ep = (const unsigned char *)sep + 4;
                out->body_hash = fnv_update(out->body_hash, ep, extra);
                out->body_len += extra;
                if (store_body) {
                    if (len + extra > cap) {
                        size_t ncap = cap ? cap * 2 : 65536;
                        while (ncap < len + extra) ncap *= 2;
                        unsigned char *nb = realloc(buf, ncap);
                        if (!nb) { free(scratch); free(buf); return -1; }
                        buf = nb;
                        cap = ncap;
                    }
                    memcpy(buf + len, ep, extra);
                    len += extra;
                }
            }
            out->head_len = hlen;
            out->head[hlen] = '\0';
            if (sscanf(out->head, "HTTP/1.1 %d ", &out->status) != 1) out->status = 0;
            off = take;
        }
        if (got_head && off < (size_t)n) {
            size_t b = (size_t)n - off;
            out->body_hash = fnv_update(out->body_hash, scratch + off, b);
            out->body_len += b;
            if (store_body) {
                if (len + b > cap) {
                    size_t ncap = cap ? cap * 2 : 65536;
                    while (ncap < len + b) ncap *= 2;
                    unsigned char *nb = realloc(buf, ncap);
                    if (!nb) { free(scratch); free(buf); return -1; }
                    buf = nb;
                    cap = ncap;
                }
                memcpy(buf + len, scratch + off, b);
                len += b;
            }
        }
    }
    free(scratch);
    out->body = buf;
    return got_head ? 0 : -1;
}

static int fetch_ex(unsigned port, const char *method, const char *path, const char *extra_hdr,
                    hres *out, int store_body)
{
    char req[1024];
    int fd = lo_connect(port, 0);
    if (fd < 0) return -1;
    int n = snprintf(req, sizeof req, "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n%s\r\n",
                     method, path, port, extra_hdr ? extra_hdr : "");
    if (n <= 0 || (size_t)n >= sizeof req || send_all(fd, req, (size_t)n) != 0) {
        close(fd);
        return -1;
    }
    int rc = read_resp_ex(fd, out, store_body);
    close(fd);
    return rc;
}

/* ------------------------------------------------------------ white-box */

static void test_stream_unit(void)
{
    static ok_response res;
    static char head[OK_HEAD_MAX];
    int p[2], sv[2], dg[2], fd_reg, base;
    memset(&res, 0, sizeof res);
    res.fd = -1;

    CHECK("OK_HAS_RES_STREAM == 1", OK_HAS_RES_STREAM == 1);

    base = count_fds();
    CHECK("pipe + socketpair created", pipe(p) == 0 && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 &&
                                           socketpair(AF_UNIX, SOCK_DGRAM, 0, dg) == 0);
    fd_reg = open("/dev/null", O_RDONLY);
    /* Regular temp file for ok_res_file checks */
    FILE *tf = tmpfile();
    int tfd = tf ? fileno(tf) : -1;
    if (tfd >= 0) {
        ssize_t w = write(tfd, "0123456789", 10);
        (void)w;
    }

    /* Basic 200 pipe stream */
    CHECK("ok_res_stream 200 pipe succeeds",
          ok_res_stream(&res, 200, p[0], 12345ULL, "application/octet-stream") == 0 &&
              res.kind == OK_RK_STREAM && res.status == 200 && res.stream_len == 12345ULL &&
              res.fd >= 0 && res.fd != p[0]);
    CHECK("dup fd has O_NONBLOCK and FD_CLOEXEC",
          (fcntl(res.fd, F_GETFL) & O_NONBLOCK) != 0 && (fcntl(res.fd, F_GETFD) & FD_CLOEXEC) != 0);
    {
        size_t n = ok__head(head, sizeof head, res.status, res.mime, res.len, &res);
        CHECK("200 head: Content-Length, Content-Type, no Accept-Ranges/Content-Range",
              n > 0 && strstr(head, "HTTP/1.1 200 OK\r\n") &&
                  strstr(head, "\r\nContent-Type: application/octet-stream\r\n") &&
                  strstr(head, "\r\nContent-Length: 12345\r\n") &&
                  !strstr(head, "Accept-Ranges:") && !strstr(head, "Content-Range:"));
    }

    /* Invalid calls must fail with EINVAL and leave res untouched */
    {
        int old_fd = res.fd;
        int bad_statuses[] = { 0, 199, 201, 204, 205, 304, 400, 404, 416, 500, 600 };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(bad_statuses); i++)
            if (ok_res_stream(&res, bad_statuses[i], p[0], 10, "a/b") != -1 || errno != EINVAL) all = 0;
        if (ok_res_stream(NULL, 200, p[0], 10, "a/b") != -1 || errno != EINVAL) all = 0;
        if (ok_res_stream(&res, 206, p[0], 0, "a/b") != -1 || errno != EINVAL) all = 0;
        if (ok_res_stream(&res, 200, p[0], 10, NULL) != -1 || errno != EINVAL) all = 0;
        if (ok_res_stream(&res, 200, p[0], 10, "") != -1 || errno != EINVAL) all = 0;
        if (ok_res_stream(&res, 200, p[0], 10, "a/b\r\nX: 1") != -1 || errno != EINVAL) all = 0;
        if (ok_res_stream(&res, 200, -1, 10, "a/b") != -1 || errno != EINVAL) all = 0;
        if (ok_res_stream(&res, 200, p[1], 10, "a/b") != -1 || errno != EINVAL) all = 0; /* write end */
        if (ok_res_stream(&res, 200, fd_reg, 10, "a/b") != -1 || errno != EINVAL) all = 0; /* /dev/null */
        if (tfd >= 0 && (ok_res_stream(&res, 200, tfd, 10, "a/b") != -1 || errno != EINVAL)) all = 0; /* regular file */
        if (ok_res_stream(&res, 200, dg[0], 10, "a/b") != -1 || errno != EINVAL) all = 0; /* SOCK_DGRAM */
        CHECK("invalid args/fds rejected (EINVAL) and previous res kept",
              all && res.kind == OK_RK_STREAM && res.fd == old_fd && res.stream_len == 12345ULL);
    }

    /* Cache + headers on 200 stream */
    CHECK("ok_res_cache works on 200 stream",
          ok_res_cache(&res, "tag-200", 1) == 0 && res.immutable == 1 && strcmp(res.etag, "tag-200") == 0);
    CHECK("ETag header conflicts with ok_res_cache (EEXIST)",
          ok_res_header(&res, "ETag", "\"other\"") == -1 && errno == EEXIST);
    CHECK("Accept-Ranges: bytes allowed on stream; bad/dup rejected",
          ok_res_header(&res, "accept-ranges", "bytes") == 0 &&
              ok_res_header(&res, "Accept-Ranges", "none") == -1 && errno == EEXIST);
    CHECK("Content-Range refused on 200 stream (EINVAL)",
          ok_res_header(&res, "Content-Range", "bytes 0-12344/12345") == -1 && errno == EINVAL);

    /* Replacement closes previous fd (verified via EPIPE on write end after p[0] closed) */
    {
        int p2[2];
        char b = 'x';
        CHECK("replacement pipe created", pipe(p2) == 0);
        CHECK("set stream on p2", ok_res_stream(&res, 200, p2[0], 100, "text/plain") == 0);
        close(p2[0]); /* only res.fd holds read end now */
        CHECK("replace stream with ok_res_bytes closes old dup fd",
              ok_res_bytes(&res, 200, "text/plain", "ok", 2) == 0 && res.fd == -1);
#if defined(__APPLE__) && defined(F_SETNOSIGPIPE)
        (void)fcntl(p2[1], F_SETNOSIGPIPE, 1);
        ssize_t w = write(p2[1], &b, 1);
        int e = errno;
#else
        sigset_t ps, old;
        sigemptyset(&ps);
        sigaddset(&ps, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &ps, &old);
        ssize_t w = write(p2[1], &b, 1);
        int e = errno;
        struct timespec zero = { 0, 0 };
        sigtimedwait(&ps, NULL, &zero);
        pthread_sigmask(SIG_SETMASK, &old, NULL);
#endif
        close(p2[1]);
        CHECK("replaced stream write end gets EPIPE", w == -1 && e == EPIPE);
    }

    /* 206 > 4 GiB stream + Content-Range + Accept-Ranges + ok_res_cache */
    {
        unsigned long long len206 = 4294979641ULL; /* 4 GiB + 12345 */
        unsigned long long first = 4294967290ULL;
        unsigned long long last = first + len206 - 1ULL;
        unsigned long long total = 9000000000ULL;
        char cr[96];
        snprintf(cr, sizeof cr, "bytes %llu-%llu/%llu", first, last, total);
        CHECK("206 socketpair stream > 4 GiB succeeds",
              ok_res_stream(&res, 206, sv[0], len206, "application/octet-stream") == 0 &&
                  ok_res_cache(&res, "r-4g", 1) == 0 &&
                  ok_res_header(&res, "content-range", cr) == 0 &&
                  ok_res_header(&res, "Accept-Ranges", "bytes") == 0 &&
                  ok_res_header(&res, "Content-Disposition", "attachment; filename=\"big.bin\"") == 0);
        size_t n = ok__head(head, sizeof head, res.status, res.mime, res.len, &res);
        char want_cl[64], want_cr[128];
        snprintf(want_cl, sizeof want_cl, "\r\nContent-Length: %llu\r\n", len206);
        snprintf(want_cr, sizeof want_cr, "\r\nContent-Range: %s\r\n", cr);
        CHECK("206 > 4 GiB head serialized cleanly",
              n > 0 && strstr(head, "HTTP/1.1 206 Partial Content\r\n") &&
                  strstr(head, want_cl) && strstr(head, want_cr) &&
                  strstr(head, "\r\nAccept-Ranges: bytes\r\n") &&
                  strstr(head, "\r\nETag: \"r-4g\"\r\n") &&
                  strstr(head, "\r\nCache-Control: private, max-age=31536000, immutable\r\n"));
        CHECK("duplicate Content-Range -> EEXIST",
              ok_res_header(&res, "Content-Range", cr) == -1 && errno == EEXIST);
    }

    /* Content-Range validation edge cases */
    {
        int all = 1;
        ok_res_stream(&res, 206, p[0], 100, "a/b");
        static const char *bad_206[] = {
            "bytes 0-98/1000", "bytes 0-100/1000", "bytes 10-5/1000", "bytes 0-99/99",
            "bytes 0-99/0", "bytes */100", "items 0-99/1000", "bytes 0-99/", "bytes -99/100",
            "bytes 0-18446744073709551616/18446744073709551617", "1"
        };
        for (size_t i = 0; i < OK_COUNTOF(bad_206); i++)
            if (ok_res_header(&res, "Content-Range", bad_206[i]) != -1 || errno != EINVAL) all = 0;
        CHECK("bad/mismatched Content-Range on 206 refused (EINVAL)", all);
        CHECK("unknown-total Content-Range bytes 0-99/* accepted on 206",
              ok_res_header(&res, "Content-Range", "bytes 0-99/*") == 0);
        CHECK("Accept-Ranges invalid values refused (EINVAL)",
              ok_res_header(&res, "Accept-Ranges", "1") == -1 && errno == EINVAL &&
                  ok_res_header(&res, "Accept-Ranges", "bytes, none") == -1 && errno == EINVAL &&
                  ok_res_header(&res, "Accept-Ranges", "none") == 0);
        CHECK("416 Content-Range bytes */total allowed; bad refused",
              ok_res_error(&res, 416, "range") == 0 &&
                  ok_res_header(&res, "Content-Range", "bytes 0-0/10") == -1 && errno == EINVAL &&
                  ok_res_header(&res, "Content-Range", "bytes */*") == -1 && errno == EINVAL &&
                  ok_res_header(&res, "Content-Range", "bytes */8589934592") == 0);
    }

    /* ok_res_file still forbids Accept-Ranges (EEXIST) and Content-Range (EINVAL/EEXIST) */
    if (tfd >= 0) {
        ok_request fq;
        char raw[] = "GET /f HTTP/1.1\r\nHost: 127.0.0.1:80\r\nRange: bytes=0-3\r\n\r\n";
        memset(&fq, 0, sizeof fq);
        ok__parse_request(raw, sizeof raw - 1, 80, &fq);
        CHECK("ok_res_file 200 refuses Accept-Ranges (EEXIST) and Content-Range (EINVAL)",
              ok_res_file(&res, NULL, tfd, "text/plain") == 0 &&
                  ok_res_header(&res, "Accept-Ranges", "bytes") == -1 && errno == EEXIST &&
                  ok_res_header(&res, "Content-Range", "bytes 0-9/10") == -1 && errno == EINVAL);
        CHECK("ok_res_file 206 refuses Content-Range (EEXIST) and Accept-Ranges (EEXIST)",
              ok_res_file(&res, &fq, tfd, "text/plain") == 0 && res.status == 206 &&
                  ok_res_header(&res, "Content-Range", "bytes 0-3/10") == -1 && errno == EEXIST &&
                  ok_res_header(&res, "Accept-Ranges", "bytes") == -1 && errno == EEXIST);
    }

    ok__res_reset(&res);
    close(p[0]);
    close(p[1]);
    close(sv[0]);
    close(sv[1]);
    close(dg[0]);
    close(dg[1]);
    if (fd_reg >= 0) close(fd_reg);
    if (tf) fclose(tf);
    CHECK("unit: no fd leaked", count_fds() == base);
}

/* ------------------------------------------------------------ live harness */

enum {
    PM_NORMAL = 0,
    PM_SHORT,
    PM_EXCESS,
    PM_PAUSE_MID,
    PM_STALL_FOREVER,
    PM_FLOOD,
    PM_SLOW_STEADY,
    PM_GATE
};

typedef struct prod {
    pthread_t th;
    int fd;
    int mode;
    unsigned long long total_len;
    unsigned long long write_len;
    unsigned long long seed;
    int pause_ms;
    int use_sock;
    atomic_int started;
    atomic_int done;
    atomic_int saw_epipe;
    atomic_ullong written;
    atomic_ullong first_eagain;
    atomic_llong started_at;
    atomic_llong epipe_at;
    struct prod *next;
} prod;

static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pcv = PTHREAD_COND_INITIALIZER;
static prod *g_prods;
static int g_gate_open;

static void fill_pattern(unsigned char *buf, size_t n, unsigned long long off, unsigned long long seed)
{
    /* Fast deterministic per-byte pattern (8 bytes at a time) */
    size_t i = 0;
    uint64_t k = seed * 0x9e3779b97f4a7c15ULL + 0x517cc1b727220a95ULL;
    for (; i + 8 <= n; i += 8) {
        uint64_t v = (off + i) ^ k;
        v ^= v >> 33;
        v *= 0xff51afd7ed558ccdULL;
        memcpy(buf + i, &v, 8);
    }
    for (; i < n; i++) buf[i] = (unsigned char)((off + i + seed) & 0xFF);
}

static uint64_t pattern_hash(unsigned long long len, unsigned long long seed)
{
    unsigned char chunk[65536];
    uint64_t h = 14695981039346656037ULL;
    unsigned long long off = 0;
    while (off < len) {
        size_t n = (len - off) < sizeof chunk ? (size_t)(len - off) : sizeof chunk;
        fill_pattern(chunk, n, off, seed);
        h = fnv_update(h, chunk, n);
        off += n;
    }
    return h;
}

static void *prod_main(void *arg)
{
    prod *p = arg;
    /* Block SIGPIPE ONLY in producer threads so the server loop thread keeps
     * default SIGPIPE disposition (catching any uncontained SIGPIPE in splice).
     * On Darwin, pipe write(2) delivers SIGPIPE process-wide unless F_SETNOSIGPIPE
     * is set on the write end. */
    sigset_t ps;
    sigemptyset(&ps);
    sigaddset(&ps, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &ps, NULL);
#if defined(__APPLE__) && defined(F_SETNOSIGPIPE)
    if (!p->use_sock) (void)fcntl(p->fd, F_SETNOSIGPIPE, 1);
#endif
#ifdef SO_NOSIGPIPE
    if (p->use_sock) {
        int one = 1;
        (void)setsockopt(p->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
#endif

    unsigned char *buf = malloc(262144);
    if (!buf) {
        close(p->fd);
        atomic_store(&p->done, 1);
        return NULL;
    }
    atomic_store(&p->started_at, now_ms());
    atomic_store(&p->started, 1);

    if (p->mode == PM_FLOOD) {
        int fl = fcntl(p->fd, F_GETFL);
        if (fl >= 0) fcntl(p->fd, F_SETFL, fl | O_NONBLOCK);
        memset(buf, 'F', 65536);
        unsigned long long tot = 0, first_ea = 0;
        long long end = now_ms() + 6000;
        while (now_ms() < end) {
            ssize_t w = p->use_sock ? send(p->fd, buf, 65536, TEST_SEND_FLAGS) : write(p->fd, buf, 65536);
            if (w > 0) {
                tot += (unsigned long long)w;
                atomic_store(&p->written, tot);
                continue;
            }
            if (w < 0 && errno == EINTR) continue;
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (!first_ea) {
                    first_ea = tot ? tot : 1;
                    atomic_store(&p->first_eagain, first_ea);
                }
                msleep(5);
                continue;
            }
            if (w < 0 && (errno == EPIPE || errno == ECONNRESET)) {
                atomic_store(&p->epipe_at, now_ms());
                atomic_store(&p->saw_epipe, 1);
            }
            break;
        }
        close(p->fd);
        free(buf);
        atomic_store(&p->done, 1);
        return NULL;
    }

    if (p->mode == PM_GATE) {
        /* Wait until g_gate_open or poll shows peer gone, then write 1 chunk. */
        pthread_mutex_lock(&g_pmu);
        while (!g_gate_open) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 20000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&g_pcv, &g_pmu, &ts);
            if (g_gate_open) break;
            pthread_mutex_unlock(&g_pmu);
            /* Probe whether read end was closed via poll(POLLERR) */
            struct pollfd pf = { p->fd, POLLOUT, 0 };
            if (poll(&pf, 1, 0) > 0 && (pf.revents & (POLLERR | POLLHUP))) {
                char z = 0;
                ssize_t w = p->use_sock ? send(p->fd, &z, 1, TEST_SEND_FLAGS) : write(p->fd, &z, 1);
                if (w < 0 && (errno == EPIPE || errno == ECONNRESET)) {
                    atomic_store(&p->epipe_at, now_ms());
                    atomic_store(&p->saw_epipe, 1);
                    close(p->fd);
                    free(buf);
                    atomic_store(&p->done, 1);
                    return NULL;
                }
            }
            pthread_mutex_lock(&g_pmu);
        }
        pthread_mutex_unlock(&g_pmu);
    }

    if (p->mode == PM_STALL_FOREVER) {
        /* Write optional initial prefix, then sit idle until EPIPE or 5s cap. */
        if (p->write_len > 0) {
            size_t n = p->write_len < 262144 ? (size_t)p->write_len : 262144;
            fill_pattern(buf, n, 0, p->seed);
            ssize_t w = p->use_sock ? send(p->fd, buf, n, TEST_SEND_FLAGS) : write(p->fd, buf, n);
            if (w > 0) atomic_store(&p->written, (unsigned long long)w);
        }
        long long end = now_ms() + 5000;
        while (now_ms() < end) {
            struct pollfd pf = { p->fd, POLLOUT, 0 };
            if (poll(&pf, 1, 20) > 0 && (pf.revents & (POLLERR | POLLHUP))) {
                char z = 0;
                ssize_t w = p->use_sock ? send(p->fd, &z, 1, TEST_SEND_FLAGS) : write(p->fd, &z, 1);
                if (w < 0 && (errno == EPIPE || errno == ECONNRESET)) {
                    atomic_store(&p->epipe_at, now_ms());
                    atomic_store(&p->saw_epipe, 1);
                }
                break;
            }
        }
        close(p->fd);
        free(buf);
        atomic_store(&p->done, 1);
        return NULL;
    }

    unsigned long long off = 0, target = p->write_len;
    int paused = 0;
    while (off < target) {
        if (p->mode == PM_PAUSE_MID && !paused && off >= target / 2) {
            paused = 1;
            msleep(p->pause_ms);
        }
        if (p->mode == PM_SLOW_STEADY && off > 0) msleep(p->pause_ms);
        size_t chunk = (p->mode == PM_SLOW_STEADY) ? 131072 : 262144;
        if (target - off < chunk) chunk = (size_t)(target - off);
        if (p->seed) fill_pattern(buf, chunk, off, p->seed);
        else memset(buf, (int)((off >> 18) & 0x7F), chunk);
        size_t sent = 0;
        while (sent < chunk) {
            ssize_t w = p->use_sock ? send(p->fd, buf + sent, chunk - sent, TEST_SEND_FLAGS)
                                    : write(p->fd, buf + sent, chunk - sent);
            if (w < 0) {
                if (errno == EINTR) continue;
                if (errno == EPIPE || errno == ECONNRESET) {
                    atomic_store(&p->epipe_at, now_ms());
                    atomic_store(&p->saw_epipe, 1);
                }
                goto out;
            }
            if (w == 0) goto out;
            sent += (size_t)w;
            off += (unsigned long long)w;
            atomic_store(&p->written, off);
        }
    }
out:
    close(p->fd);
    free(buf);
    atomic_store(&p->done, 1);
    return NULL;
}

static prod *spawn_prod(int wfd, int use_sock, int mode, unsigned long long total_len,
                        unsigned long long write_len, unsigned long long seed, int pause_ms)
{
    prod *p = calloc(1, sizeof *p);
    if (!p) { close(wfd); return NULL; }
    p->fd = wfd;
    p->use_sock = use_sock;
    p->mode = mode;
    p->total_len = total_len;
    p->write_len = write_len;
    p->seed = seed;
    p->pause_ms = pause_ms;
    pthread_mutex_lock(&g_pmu);
    p->next = g_prods;
    g_prods = p;
    pthread_mutex_unlock(&g_pmu);
    if (pthread_create(&p->th, NULL, prod_main, p) != 0) {
        close(wfd);
        atomic_store(&p->done, 1);
    }
    return p;
}

static prod *last_prod(void)
{
    pthread_mutex_lock(&g_pmu);
    prod *p = g_prods;
    pthread_mutex_unlock(&g_pmu);
    return p;
}

static int wait_epipe(prod *p, int timeout_ms)
{
    long long end = now_ms() + timeout_ms;
    while (now_ms() < end) {
        if (atomic_load(&p->saw_epipe)) return 1;
        if (atomic_load(&p->done)) return atomic_load(&p->saw_epipe);
        msleep(5);
    }
    return atomic_load(&p->saw_epipe);
}

static void join_prods(void)
{
    pthread_mutex_lock(&g_pmu);
    g_gate_open = 1;
    pthread_cond_broadcast(&g_pcv);
    prod *p = g_prods;
    g_prods = NULL;
    pthread_mutex_unlock(&g_pmu);
    while (p) {
        prod *n = p->next;
        pthread_join(p->th, NULL);
        free(p);
        p = n;
    }
    pthread_mutex_lock(&g_pmu);
    g_gate_open = 0;
    pthread_mutex_unlock(&g_pmu);
}

static unsigned long long q_u64(const ok_request *req, const char *k, unsigned long long def)
{
    char b[32];
    if (ok_req_param(req, k, b, sizeof b, NULL) != OK_PARAM_OK || !b[0]) return def;
    return strtoull(b, NULL, 10);
}

static int h_ping(const ok_request *req, ok_response *res, void *user)
{
    (void)req;
    (void)user;
    return ok_res_bytes(res, 200, "text/plain", "pong", 4);
}

static int h_stream(const ok_request *req, ok_response *res, void *user)
{
    (void)user;
    unsigned long long len = q_u64(req, "len", 65536);
    unsigned long long wlen = q_u64(req, "wlen", len);
    unsigned long long seed = q_u64(req, "seed", 7);
    int status = (int)q_u64(req, "status", 200);
    int use_sock = (int)q_u64(req, "sock", 0);
    int mode = (int)q_u64(req, "mode", PM_NORMAL);
    int pause_ms = (int)q_u64(req, "pause", 0);
    unsigned long long cr_first = q_u64(req, "first", 0);
    unsigned long long cr_total = q_u64(req, "total", 0);

    int fds[2];
    if (use_sock) {
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return -1;
    } else {
        if (pipe(fds) != 0) return -1;
    }
    if (ok_res_stream(res, status, fds[0], len, "application/octet-stream") != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    close(fds[0]);

    if (status == 206 && cr_total > 0) {
        char cr[96];
        snprintf(cr, sizeof cr, "bytes %llu-%llu/%llu", cr_first, cr_first + len - 1ULL, cr_total);
        if (ok_res_header(res, "Content-Range", cr) != 0) { close(fds[1]); return -1; }
    }
    if (ok_res_header(res, "Accept-Ranges", "bytes") != 0) { close(fds[1]); return -1; }
    if (ok_res_cache(res, "stream-etag-1", 1) != 0) { close(fds[1]); return -1; }
    if (ok_res_header(res, "X-Stream-Mode", use_sock ? "sock" : "pipe") != 0) { close(fds[1]); return -1; }

    /* For HEAD or zero-length streams, no body is sent: close write end immediately. */
    if (strcmp(ok_req_method(req), "HEAD") == 0 || len == 0) {
        close(fds[1]);
        return 0;
    }
    if (!spawn_prod(fds[1], use_sock, mode, len, wlen, seed, pause_ms)) return -1;
    return 0;
}

typedef struct srv {
    ok_app *app;
    unsigned port;
    pthread_t th;
    int rc;
    long long stopped_in;
} srv;

static void *srv_thread(void *arg)
{
    srv *s = arg;
    s->rc = ok_app_run(s->app);
    return NULL;
}

static const ok_route g_routes[] = {
    { "/ping", h_ping },
    { "/stream", h_stream },
};

static int srv_start(srv *s, unsigned workers, unsigned timeout_ms, unsigned max_clients, int service_mode)
{
    ok_config cfg;
    memset(s, 0, sizeof *s);
    memset(&cfg, 0, sizeof cfg);
    cfg.workers = workers;
    cfg.timeout_ms = timeout_ms;
    cfg.max_clients = max_clients;
    if (service_mode) {
        cfg.service_listener = OK_SERVICE_FILES;
        cfg.write_handler = h_stream;
    } else {
        cfg.routes = g_routes;
        cfg.route_count = OK_COUNTOF(g_routes);
    }
    s->app = ok_app_open(&cfg);
    if (!s->app) return -1;
    s->port = ok_app_port(s->app);
    if (pthread_create(&s->th, NULL, srv_thread, s) != 0) {
        ok_app_free(s->app);
        s->app = NULL;
        return -1;
    }
    return 0;
}

static int srv_stop(srv *s)
{
    long long t0 = now_ms();
    ok_app_stop(s->app);
    pthread_join(s->th, NULL);
    s->stopped_in = now_ms() - t0;
    ok_app_free(s->app);
    s->app = NULL;
    return s->rc;
}

typedef struct client_job {
    unsigned port;
    char path[256];
    unsigned long long expect_len;
    uint64_t expect_hash;
    int ok;
} client_job;

static void *client_worker(void *arg)
{
    client_job *j = arg;
    hres r;
    if (fetch_ex(j->port, "GET", j->path, NULL, &r, 0) == 0 &&
        r.status == 200 && r.body_len == j->expect_len && r.body_hash == j->expect_hash)
        j->ok = 1;
    free(r.body);
    return NULL;
}

static void test_stream_live(unsigned workers)
{
    srv s;
    hres r;
    char name[160], hdr[256];
    const char *mode = workers ? "workers" : "inline";
    int base;
#define T(w) (snprintf(name, sizeof name, "%s: %s", mode, (w)), name)

    if (srv_start(&s, workers, 600, 32, 0) != 0) {
        CHECK(T("server start"), 0);
        return;
    }
    base = count_fds();

    /* 1. Pipe 200 (4 MiB) + cache/headers */
    {
        unsigned long long len = 4ULL * 1024 * 1024 + 137;
        uint64_t want = pattern_hash(len, 11);
        char path[128], cl[64];
        snprintf(path, sizeof path, "/stream?len=%llu&seed=11&sock=0", len);
        snprintf(cl, sizeof cl, "\r\nContent-Length: %llu\r\n", len);
        CHECK(T("pipe 200 4 MiB byte-exact + headers"),
              fetch_ex(s.port, "GET", path, "Range: bytes=0-9\r\n", &r, 0) == 0 &&
                  r.status == 200 && strstr(r.head, cl) &&
                  strstr(r.head, "\r\nAccept-Ranges: bytes\r\n") &&
                  strstr(r.head, "\r\nETag: \"stream-etag-1\"\r\n") &&
                  strstr(r.head, "\r\nCache-Control: private, max-age=31536000, immutable\r\n") &&
                  strstr(r.head, "\r\nX-Stream-Mode: pipe\r\n") &&
                  !strstr(r.head, "Content-Range:") &&
                  r.body_len == len && r.body_hash == want);
        free(r.body);
        join_prods();
    }

    /* 2. Pipe 206 + Content-Range + no automatic range */
    {
        unsigned long long len = 512ULL * 1024 + 33;
        uint64_t want = pattern_hash(len, 19);
        char path[160];
        snprintf(path, sizeof path, "/stream?status=206&len=%llu&first=1000&total=2000000&seed=19", len);
        CHECK(T("pipe 206 + Content-Range byte-exact"),
              fetch_ex(s.port, "GET", path, NULL, &r, 0) == 0 &&
                  r.status == 206 &&
                  strstr(r.head, "\r\nContent-Length: 524321\r\n") &&
                  strstr(r.head, "\r\nContent-Range: bytes 1000-525320/2000000\r\n") &&
                  r.body_len == len && r.body_hash == want);
        free(r.body);
        join_prods();
    }

    /* 3. AF_UNIX socketpair 200 & 206 */
    {
        unsigned long long len = 2ULL * 1024 * 1024 + 71;
        uint64_t want = pattern_hash(len, 23);
        char path[160];
        snprintf(path, sizeof path, "/stream?len=%llu&seed=23&sock=1", len);
        CHECK(T("socketpair 200 2 MiB byte-exact"),
              fetch_ex(s.port, "GET", path, NULL, &r, 0) == 0 &&
                  r.status == 200 && strstr(r.head, "\r\nX-Stream-Mode: sock\r\n") &&
                  r.body_len == len && r.body_hash == want);
        free(r.body);
        join_prods();

        snprintf(path, sizeof path, "/stream?status=206&len=65537&first=500&total=100000&seed=29&sock=1");
        CHECK(T("socketpair 206 byte-exact"),
              fetch_ex(s.port, "GET", path, NULL, &r, 0) == 0 &&
                  r.status == 206 &&
                  strstr(r.head, "\r\nContent-Range: bytes 500-66036/100000\r\n") &&
                  r.body_len == 65537 && r.body_hash == pattern_hash(65537, 29));
        free(r.body);
        join_prods();
    }

    /* 4. Zero-length 200 stream and HEAD request */
    {
        CHECK(T("zero-length 200 stream"),
              fetch_ex(s.port, "GET", "/stream?len=0", NULL, &r, 0) == 0 &&
                  r.status == 200 && strstr(r.head, "\r\nContent-Length: 0\r\n") && r.body_len == 0);
        free(r.body);
        CHECK(T("HEAD 206 > 4 GiB stream: headers only"),
              fetch_ex(s.port, "HEAD",
                       "/stream?status=206&len=4294979641&first=10&total=9000000000", NULL, &r, 0) == 0 &&
                  r.status == 206 &&
                  strstr(r.head, "\r\nContent-Length: 4294979641\r\n") &&
                  strstr(r.head, "\r\nContent-Range: bytes 10-4294979650/9000000000\r\n") &&
                  r.body_len == 0);
        free(r.body);
        CHECK(T("basic/HEAD/0-len: no fd leak"), fds_settle(base, 2000) == base);
    }

    /* 5. Short stream (EOF before Content-Length): pipe + socketpair + 0-byte EOF */
    for (int sock = 0; sock <= 1; sock++) {
        char path[160];
        snprintf(path, sizeof path, "/stream?len=262144&wlen=65536&seed=31&sock=%d", sock);
        CHECK(T(sock ? "socketpair short stream aborts < Content-Length"
                     : "pipe short stream aborts < Content-Length"),
              fetch_ex(s.port, "GET", path, NULL, &r, 0) == 0 &&
                  r.status == 200 && strstr(r.head, "\r\nContent-Length: 262144\r\n") &&
                  r.body_len < 262144);
        free(r.body);
        join_prods();

        snprintf(path, sizeof path, "/stream?len=65536&wlen=0&seed=31&sock=%d", sock);
        CHECK(T(sock ? "socketpair immediate HUP aborts cleanly"
                     : "pipe immediate HUP aborts cleanly"),
              fetch_ex(s.port, "GET", path, NULL, &r, 0) == 0 &&
                  r.status == 200 && r.body_len == 0);
        free(r.body);
        join_prods();
    }
    CHECK(T("short streams: no fd leak"), fds_settle(base, 2000) == base);

    /* 6. Excess bytes (producer writes > Content-Length): exact length sent, producer sees EPIPE */
    for (int sock = 0; sock <= 1; sock++) {
        unsigned long long len = 131072;
        uint64_t want = pattern_hash(len, 41);
        char path[160];
        snprintf(path, sizeof path, "/stream?len=%llu&wlen=2097152&seed=41&sock=%d", len, sock);
        CHECK(T(sock ? "socketpair excess: exact length delivered" : "pipe excess: exact length delivered"),
              fetch_ex(s.port, "GET", path, NULL, &r, 0) == 0 &&
                  r.status == 200 && strstr(r.head, "\r\nContent-Length: 131072\r\n") &&
                  r.body_len == len && r.body_hash == want);
        free(r.body);
        prod *p = last_prod();
        CHECK(T(sock ? "socketpair excess: producer sees EPIPE" : "pipe excess: producer sees EPIPE"),
              p && wait_epipe(p, 2000));
        join_prods();
    }
    CHECK(T("excess streams: no fd leak"), fds_settle(base, 2000) == base);

    /* 7. Concurrent streams while /ping stays fast (no handler/worker blocked) */
    {
        pthread_t th[8];
        client_job cj[8];
        unsigned long long len = 524288;
        int all = 1, pings = 1;
        for (int i = 0; i < 8; i++) {
            cj[i].port = s.port;
            cj[i].expect_len = len;
            cj[i].expect_hash = pattern_hash(len, (unsigned long long)(50 + i));
            cj[i].ok = 0;
            snprintf(cj[i].path, sizeof cj[i].path,
                     "/stream?len=%llu&seed=%d&mode=%d&pause=120&sock=%d",
                     len, 50 + i, PM_PAUSE_MID, i & 1);
            pthread_create(&th[i], NULL, client_worker, &cj[i]);
        }
        msleep(30);
        for (int i = 0; i < 6; i++) {
            long long t = now_ms();
            if (fetch_ex(s.port, "GET", "/ping", NULL, &r, 1) != 0 ||
                r.status != 200 || r.body_len != 4 || memcmp(r.body, "pong", 4) != 0 ||
                now_ms() - t > 250)
                pings = 0;
            free(r.body);
        }
        for (int i = 0; i < 8; i++) {
            pthread_join(th[i], NULL);
            all &= cj[i].ok;
        }
        join_prods();
        CHECK(T("8 concurrent mixed pipe/sock streams byte-exact"), all);
        CHECK(T("/ping stays fast while streams run (no worker held)"), pings);
        CHECK(T("concurrent: no fd leak"), fds_settle(base, 2000) == base);
    }

    /* 8. Client disconnect while producer paused (SW_IN) -> prompt EPIPE + no leak */
    {
        int fd = lo_connect(s.port, 0);
        char buf[512];
        snprintf(hdr, sizeof hdr,
                 "GET /stream?len=1048576&mode=%d HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                 PM_GATE, s.port);
        send_all(fd, hdr, strlen(hdr));
        recv(fd, buf, sizeof buf, 0); /* response headers */
        msleep(40);
        prod *p = last_prod();
        close(fd);
        CHECK(T("client disconnect while waiting on producer -> prompt EPIPE"),
              p && wait_epipe(p, 1500));
        join_prods();
        CHECK(T("disconnect: no fd leak"), fds_settle(base, 2000) == base);
    }

    /* 9. Backpressure + stalled client cut -> bounded write + EPIPE */
    for (int sock = 0; sock <= 1; sock++) {
        int fd = lo_connect(s.port, 4096);
        snprintf(hdr, sizeof hdr,
                 "GET /stream?len=1073741824&mode=%d&sock=%d HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                 PM_FLOOD, sock, s.port);
        send_all(fd, hdr, strlen(hdr));
        msleep(200);
        prod *p = last_prod();
        int got_epipe = p && wait_epipe(p, 4000);
        unsigned long long first_ea = p ? atomic_load(&p->first_eagain) : 0;
        unsigned long long written = p ? atomic_load(&p->written) : 0;
        long long took = p ? atomic_load(&p->epipe_at) - atomic_load(&p->started_at) : 99999;
        printf("# %s %s flood: first_eagain=%llu written=%llu took=%lld ms\n",
               mode, sock ? "sock" : "pipe", first_ea, written, took);
        CHECK(T(sock ? "sock backpressure: bounded bytes accepted" : "pipe backpressure: bounded bytes accepted"),
              first_ea > 0 && written < 32ULL * 1024 * 1024);
        CHECK(T(sock ? "sock stalled client cut -> EPIPE" : "pipe stalled client cut -> EPIPE"),
              got_epipe && took < 4000);
        close(fd);
        join_prods();
    }
    CHECK(T("backpressure: no fd leak"), fds_settle(base, 2000) == base);

    /* 10. Stalled producer timeout (both at byte 0 and after prefix) -> cut, no infinite hang */
    {
        long long t0 = now_ms();
        CHECK(T("stalled producer at byte 0 cut at timeout_ms"),
              fetch_ex(s.port, "GET", "/stream?len=1048576&wlen=0&mode=4", NULL, &r, 0) == 0 &&
                  r.status == 200 && r.body_len == 0 && now_ms() - t0 < 2500);
        free(r.body);
        prod *p = last_prod();
        CHECK(T("stalled producer at byte 0 sees EPIPE"), p && wait_epipe(p, 1500));
        join_prods();

        t0 = now_ms();
        CHECK(T("stalled producer mid-stream cut at timeout_ms"),
              fetch_ex(s.port, "GET", "/stream?len=1048576&wlen=16384&mode=4", NULL, &r, 0) == 0 &&
                  r.status == 200 && r.body_len == 16384 && now_ms() - t0 < 2500);
        free(r.body);
        p = last_prod();
        CHECK(T("stalled producer mid-stream sees EPIPE"), p && wait_epipe(p, 1500));
        join_prods();
        CHECK(T("stalled producer: no fd leak"), fds_settle(base, 2000) == base);
    }

    /* 11. Steady slow producer survives past timeout_ms (600 ms) */
    {
        unsigned long long len = 655360; /* 5 x 128 KiB, 220 ms pause -> ~900 ms > 600 ms */
        uint64_t want = pattern_hash(len, 61);
        long long t0 = now_ms();
        char path[160];
        snprintf(path, sizeof path, "/stream?len=%llu&seed=61&mode=%d&pause=220", len, PM_SLOW_STEADY);
        CHECK(T("steady slow producer completes past timeout_ms"),
              fetch_ex(s.port, "GET", path, NULL, &r, 0) == 0 &&
                  r.status == 200 && r.body_len == len && r.body_hash == want &&
                  now_ms() - t0 >= 750);
        free(r.body);
        join_prods();
    }

    /* 12. No busy loop while waiting on paused producer (CPU check) */
    {
        int fd = lo_connect(s.port, 0);
        char buf[512];
        snprintf(hdr, sizeof hdr,
                 "GET /stream?len=1048576&mode=%d HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                 PM_GATE, s.port);
        send_all(fd, hdr, strlen(hdr));
        recv(fd, buf, sizeof buf, 0);
        msleep(30);
        double c0 = cpu_ms();
        msleep(350);
        double c1 = cpu_ms();
        printf("# %s paused stream CPU over 350 ms: %.2f ms\n", mode, c1 - c0);
        CHECK(T("paused stream: no busy loop (< 40 ms CPU over 350 ms)"), c1 - c0 < 40.0);
        close(fd);
        join_prods();
        CHECK(T("paused stream: no fd leak"), fds_settle(base, 2000) == base);
    }

    /* 12b. Delayed-source half-closed client (shutdown SHUT_WR): no drop, no POLLIN busy loop */
    for (int sock = 0; sock <= 1; sock++) {
        unsigned long long len = 262144;
        uint64_t want = pattern_hash(len, (unsigned long long)(73 + sock));
        int fd = lo_connect(s.port, 0);
        snprintf(hdr, sizeof hdr,
                 "GET /stream?len=%llu&seed=%d&mode=%d&sock=%d HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                 len, 73 + sock, PM_GATE, sock, s.port);
        send_all(fd, hdr, strlen(hdr));
        shutdown(fd, SHUT_WR); /* legitimate HTTP/1.1 client half-close */
        msleep(30);
        double c0 = cpu_ms();
        msleep(250);
        double c1 = cpu_ms();
        printf("# %s %s half-closed delayed CPU over 250 ms: %.2f ms\n",
               mode, sock ? "sock" : "pipe", c1 - c0);
        CHECK(T(sock ? "sock half-closed delayed: no POLLIN busy loop (< 40 ms CPU)"
                     : "pipe half-closed delayed: no POLLIN busy loop (< 40 ms CPU)"),
              c1 - c0 < 40.0);
        pthread_mutex_lock(&g_pmu);
        g_gate_open = 1;
        pthread_cond_broadcast(&g_pcv);
        pthread_mutex_unlock(&g_pmu);
        CHECK(T(sock ? "sock half-closed delayed: full body delivered byte-exact"
                     : "pipe half-closed delayed: full body delivered byte-exact"),
              read_resp_ex(fd, &r, 0) == 0 && r.status == 200 &&
                  r.body_len == len && r.body_hash == want);
        free(r.body);
        close(fd);
        join_prods();
    }
    {
        int fd = lo_connect(s.port, 0);
        long long t0 = now_ms();
        snprintf(hdr, sizeof hdr,
                 "GET /stream?len=1048576&wlen=0&mode=%d HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                 PM_STALL_FOREVER, s.port);
        send_all(fd, hdr, strlen(hdr));
        shutdown(fd, SHUT_WR);
        CHECK(T("half-closed stalled producer still cut at timeout_ms"),
              read_resp_ex(fd, &r, 0) == 0 && r.status == 200 &&
                  r.body_len == 0 && now_ms() - t0 < 2500);
        free(r.body);
        close(fd);
        prod *p = last_prod();
        CHECK(T("half-closed stalled producer sees EPIPE"), p && wait_epipe(p, 1500));
        join_prods();
        CHECK(T("half-closed regressions: no fd leak"), fds_settle(base, 2000) == base);
    }

    /* 13. Clean shutdown with live stream: ends within drain window, producer sees EPIPE */
    {
        int fd = lo_connect(s.port, 0);
        char buf[512];
        snprintf(hdr, sizeof hdr,
                 "GET /stream?len=1048576&mode=%d HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                 PM_GATE, s.port);
        send_all(fd, hdr, strlen(hdr));
        recv(fd, buf, sizeof buf, 0);
        msleep(40);
        prod *p = last_prod();
        CHECK(T("shutdown with live stream finishes within drain window"),
              srv_stop(&s) == 0 && s.stopped_in < 1600);
        CHECK(T("shutdown closes stream fd -> producer EPIPE"), p && wait_epipe(p, 1500));
        close(fd);
        join_prods();
    }
#undef T
}

static void test_stream_perf_and_4gib(void)
{
    srv s;
    hres r;
    if (srv_start(&s, 2, 5000, 16, 0) != 0) {
        CHECK("perf: server start", 0);
        return;
    }
    int base = count_fds();

    /* Throughput benchmark: 256 MiB pipe (zero-copy splice on Linux) */
    {
        unsigned long long len = 256ULL * 1024 * 1024;
        char path[128];
        snprintf(path, sizeof path, "/stream?len=%llu&seed=0&sock=0", len);
        double t0 = now_sec();
        int rc = fetch_ex(s.port, "GET", path, NULL, &r, 0);
        double dt = now_sec() - t0;
        double gbps = dt > 0 ? ((double)len * 8.0) / (dt * 1e9) : 0.0;
        printf("# pipe 256 MiB transfer: %.3f s (%.2f Gbps)\n", dt, gbps);
        CHECK("perf: pipe 256 MiB > 1 Gbps and exact length",
              rc == 0 && r.status == 200 && r.body_len == len && gbps > 1.0);
        free(r.body);
        join_prods();
    }

    /* Throughput benchmark: 128 MiB AF_UNIX socketpair (bounded read+send) */
    {
        unsigned long long len = 128ULL * 1024 * 1024;
        char path[128];
        snprintf(path, sizeof path, "/stream?len=%llu&seed=0&sock=1", len);
        double t0 = now_sec();
        int rc = fetch_ex(s.port, "GET", path, NULL, &r, 0);
        double dt = now_sec() - t0;
        double gbps = dt > 0 ? ((double)len * 8.0) / (dt * 1e9) : 0.0;
        printf("# socketpair 128 MiB transfer: %.3f s (%.2f Gbps)\n", dt, gbps);
        CHECK("perf: socketpair 128 MiB > 1 Gbps and exact length",
              rc == 0 && r.status == 200 && r.body_len == len && gbps > 1.0);
        free(r.body);
        join_prods();
    }

    /* Real > 4 GiB live streaming transfer (4 GiB + 64 KiB = 4295032832 bytes) */
    {
        unsigned long long len = 4ULL * 1024 * 1024 * 1024 + 65536ULL;
        char path[160], cl[64];
        snprintf(path, sizeof path, "/stream?status=206&len=%llu&first=1048576&total=5000000000&seed=0&sock=0", len);
        snprintf(cl, sizeof cl, "\r\nContent-Length: %llu\r\n", len);
        double t0 = now_sec();
        int rc = fetch_ex(s.port, "GET", path, NULL, &r, 0);
        double dt = now_sec() - t0;
        double gbps = dt > 0 ? ((double)len * 8.0) / (dt * 1e9) : 0.0;
        printf("# pipe >4 GiB (4295032832 B) live 206 stream: %.3f s (%.2f Gbps)\n", dt, gbps);
        CHECK("live >4 GiB 206 stream exact bytes + Content-Range + >1 Gbps",
              rc == 0 && r.status == 206 && strstr(r.head, cl) &&
                  strstr(r.head, "\r\nContent-Range: bytes 1048576-4296081407/5000000000\r\n") &&
                  r.body_len == len && gbps > 1.0);
        free(r.body);
        join_prods();
    }

    CHECK("perf/4GiB: no fd leak", fds_settle(base, 2000) == base);
    CHECK("perf: clean stop", srv_stop(&s) == 0);
}

static void test_stream_service_listener(void)
{
    srv s;
    hres r;
    if (srv_start(&s, 1, 2000, 16, 1) != 0) {
        CHECK("service: server start", 0);
        return;
    }
    unsigned long long len = 262144;
    uint64_t want = pattern_hash(len, 77);
    char path[160];
    snprintf(path, sizeof path, "/files/big.bin?status=206&len=%llu&first=4096&total=1000000&seed=77", len);
    CHECK("service listener: GET 206 ok_res_stream byte-exact",
          fetch_ex(s.port, "GET", path, NULL, &r, 0) == 0 &&
              r.status == 206 &&
              strstr(r.head, "\r\nContent-Length: 262144\r\n") &&
              strstr(r.head, "\r\nContent-Range: bytes 4096-266239/1000000\r\n") &&
              strstr(r.head, "\r\nAccept-Ranges: bytes\r\n") &&
              r.body_len == len && r.body_hash == want);
    free(r.body);
    join_prods();

    CHECK("service listener: HEAD 200 ok_res_stream",
          fetch_ex(s.port, "HEAD", "/files/big.bin?len=4294979641", NULL, &r, 0) == 0 &&
              r.status == 200 && strstr(r.head, "\r\nContent-Length: 4294979641\r\n") &&
              r.body_len == 0);
    free(r.body);
    CHECK("service: clean stop", srv_stop(&s) == 0);
}

static void test_stream_rst_slow_client_and_bounds(void)
{
    srv s;
    hres r;
    char hdr[256];
    if (srv_start(&s, 1, 600, 3, 0) != 0) {
        CHECK("bounds: server start", 0);
        return;
    }
    int base = count_fds();

    /* Abrupt mid-transfer RST on pipe (splice_nosigpipe) and socketpair */
    for (int sock = 0; sock <= 1; sock++) {
        int fd = lo_connect(s.port, 8192);
        char buf[4096];
        snprintf(hdr, sizeof hdr,
                 "GET /stream?len=67108864&seed=0&sock=%d HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                 sock, s.port);
        send_all(fd, hdr, strlen(hdr));
        recv(fd, buf, sizeof buf, 0);
        msleep(20);
        prod *p = last_prod();
        struct linger lg = { 1, 0 }; /* force immediate TCP RST on close */
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
        close(fd);
        CHECK(sock ? "bounds: sock abrupt RST -> producer EPIPE (no SIGPIPE crash)"
                   : "bounds: pipe abrupt RST -> producer EPIPE (no SIGPIPE crash)",
              p && wait_epipe(p, 2000));
        join_prods();
    }
    CHECK("bounds: server still healthy after RSTs",
          fetch_ex(s.port, "GET", "/ping", NULL, &r, 1) == 0 &&
              r.status == 200 && r.body_len == 4 && memcmp(r.body, "pong", 4) == 0);
    free(r.body);

    /* Resource bound: max_clients = 3 streams fill slots -> 4th gets 503 */
    {
        int fds[3];
        char buf[512];
        snprintf(hdr, sizeof hdr,
                 "GET /stream?len=1048576&mode=%d HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                 PM_GATE, s.port);
        for (int i = 0; i < 3; i++) {
            fds[i] = lo_connect(s.port, 0);
            send_all(fds[i], hdr, strlen(hdr));
            recv(fds[i], buf, sizeof buf, 0);
        }
        int fd4 = lo_connect(s.port, 0);
        int rc4 = fd4 >= 0 ? read_resp_ex(fd4, &r, 0) : -1;
        if (fd4 >= 0) close(fd4);
        CHECK("bounds: 4th client over max_clients=3 gets 503", rc4 == 0 && r.status == 503);
        free(r.body);
        for (int i = 0; i < 3; i++) close(fds[i]);
        join_prods();
        CHECK("bounds: slots recovered + no fd leak",
              fds_settle(base, 2000) == base &&
                  fetch_ex(s.port, "GET", "/ping", NULL, &r, 1) == 0 && r.status == 200);
        free(r.body);
    }

    /* Steady slow client reading past timeout_ms (600 ms) survives and completes */
    {
        unsigned long long len = 786432; /* 768 KiB */
        uint64_t want = pattern_hash(len, 83);
        int fd = lo_connect(s.port, 16384);
        snprintf(hdr, sizeof hdr,
                 "GET /stream?len=%llu&seed=83&sock=0 HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                 len, s.port);
        send_all(fd, hdr, strlen(hdr));
        long long t0 = now_ms();
        unsigned char buf[131072];
        char hbuf[4096];
        size_t hlen = 0;
        int got_head = 0, status = 0;
        unsigned long long got = 0;
        uint64_t h = 14695981039346656037ULL;
        for (;;) {
            ssize_t n = recv(fd, buf, 131072, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            size_t off = 0;
            if (!got_head) {
                size_t take = (size_t)n < sizeof hbuf - 1 - hlen ? (size_t)n : sizeof hbuf - 1 - hlen;
                memcpy(hbuf + hlen, buf, take);
                hlen += take;
                hbuf[hlen] = '\0';
                char *sep = strstr(hbuf, "\r\n\r\n");
                if (!sep) continue;
                size_t hl = (size_t)(sep - hbuf) + 4;
                size_t extra = hlen - hl;
                if (extra > 0) {
                    h = fnv_update(h, (const unsigned char *)sep + 4, extra);
                    got += extra;
                }
                hbuf[hl] = '\0';
                sscanf(hbuf, "HTTP/1.1 %d ", &status);
                got_head = 1;
                off = take;
            }
            if (got_head && off < (size_t)n) {
                h = fnv_update(h, buf + off, (size_t)n - off);
                got += (unsigned long long)((size_t)n - off);
            }
            msleep(160); /* ~768 KiB in ~6 reads -> ~960 ms > 600 ms timeout */
        }
        close(fd);
        join_prods();
        CHECK("bounds: steady slow client completes past timeout_ms",
              got_head && status == 200 && got == len && h == want && now_ms() - t0 >= 750);
    }

    CHECK("bounds: no fd leak", fds_settle(base, 2000) == base);
    CHECK("bounds: clean stop", srv_stop(&s) == 0);
}

int main(void)
{
    test_stream_unit();
    test_stream_live(0);
    test_stream_live(2);
    test_stream_perf_and_4gib();
    test_stream_service_listener();
    test_stream_rst_slow_client_and_bounds();
    printf("# %d/%d passed\n", g_run - g_fail, g_run);
    return g_fail ? 1 : 0;
}
