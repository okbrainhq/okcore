/* Background job manager + bounded SSE fan-out over pipes (see docs/jobs.md).
 *
 * Locking: `mu` guards jobs, queue, history and counters; `smu` guards
 * subscribers and the event counter. Order is always mu -> smu, so job events
 * are written in the same order their state changes happen. User callbacks
 * (fn, destroy) never run under either lock. Frames are <= PIPE_BUF and the
 * pipes are non-blocking, so each write is all-or-nothing (no torn frames)
 * and never blocks; EAGAIN (slow reader) or EPIPE (gone reader) drops the
 * subscriber. Throttled progress marks the job dirty; the heartbeat thread
 * doubles as the flush timer and emits it once its gap has elapsed. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* pipe2 */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* SO_NOSIGPIPE, SO_SNDLOWAT, pthread_cond_timedwait_relative_np */
#endif
#include <ok/jobs.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <sys/socket.h>
#endif
#include <time.h>
#include <unistd.h>

#if !defined(__APPLE__) && defined(PIPE_BUF) && PIPE_BUF < OK_JOBS_MAX_FRAME
#error "OK_JOBS_MAX_FRAME must not exceed PIPE_BUF (atomic pipe writes)"
#endif

/* Tunables / white-box test hooks (tests/test_jobs.c overrides them). */
#ifndef OK_JOBS_HEARTBEAT_MS
#define OK_JOBS_HEARTBEAT_MS 15000
#endif
#ifndef OK_JOBS_PROGRESS_MS
#define OK_JOBS_PROGRESS_MS 100 /* min gap between progress events per job */
#endif
#ifndef OKJ_ALLOC
#define OKJ_ALLOC(n) calloc(1, (n))
#endif
#ifndef OKJ_THREAD_CREATE
#define OKJ_THREAD_CREATE pthread_create
#endif
#ifndef OKJ_PIPE
#define OKJ_PIPE okj_pipe
#endif

enum { ST_QUEUED, ST_RUNNING, ST_DONE, ST_FAILED, ST_CANCELLED };
static const char *const st_name[] = { "queued", "running", "done", "failed", "cancelled" };

struct ok_job {
    ok_jobs *mgr;
    long long id;
    int state, cancel, dirty; /* dirty: throttled progress not yet emitted */
    unsigned done, total;
    long long last_emit_ms;
    int (*fn)(ok_job *, void *);
    void *arg;
    void (*destroy)(void *);
    ok_job *prev, *next; /* all jobs, id order */
    ok_job *qnext;       /* run queue / detached list */
    ok_job *tnext;       /* finished jobs, finish order (history FIFO) */
    ok_job *dnext;       /* dirty list (running jobs only, so <= workers) */
    char kind[OK_JOBS_MAX_KIND + 1];
    char message[OK_JOBS_MAX_MESSAGE + 1];
};

struct ok_jobs {
    pthread_mutex_t mu, smu;
    pthread_cond_t cv, hb_cv;
    pthread_t *threads, hb_thread;
    unsigned nthreads, capacity, unfinished, nfinished;
    int stopping, hb_stop, hb_started;
    long long next_id;
    ok_job *head, *tail;   /* all */
    ok_job *qhead, *qtail; /* queued */
    ok_job *thead, *ttail; /* finished */
    ok_job *dirty;         /* jobs with a pending throttled progress event */
    int kick;              /* smu: dirty list grew, re-plan the timer */
    long long next_event;
    int subs[OK_JOBS_MAX_SUBSCRIBERS]; /* write ends, -1 = free */
};

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int name_ok(const char *s)
{
    size_t n = 0;
    if (!s) return 0;
    for (; s[n]; n++) {
        unsigned char c = (unsigned char)s[n];
        if (n >= OK_JOBS_MAX_KIND) return 0;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == ':' || c == '-'))
            return 0;
    }
    return n > 0;
}

/* Length of the valid UTF-8 sequence at s[0..n) or 0 (strict RFC 3629). */
static size_t utf8_len(const unsigned char *s, size_t n)
{
    unsigned c = s[0], lo = 0x80, hi = 0xBF;
    size_t k;
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) k = 2;
    else if (c >= 0xE0 && c <= 0xEF) { k = 3; if (c == 0xE0) lo = 0xA0; if (c == 0xED) hi = 0x9F; }
    else if (c >= 0xF0 && c <= 0xF4) { k = 4; if (c == 0xF0) lo = 0x90; if (c == 0xF4) hi = 0x8F; }
    else return 0;
    if (k > n || s[1] < lo || s[1] > hi) return 0;
    for (size_t i = 2; i < k; i++)
        if (s[i] < 0x80 || s[i] > 0xBF) return 0;
    return k;
}

/* Copy src into dst[OK_JOBS_MAX_MESSAGE+1] as valid UTF-8: invalid bytes
 * become '?', truncation never splits a sequence. */
static void set_message(char *dst, const char *src)
{
    const unsigned char *s = (const unsigned char *)src;
    size_t n = strlen(src), i = 0, o = 0;
    while (i < n) {
        size_t k = utf8_len(s + i, n - i);
        if (o + (k ? k : 1) > OK_JOBS_MAX_MESSAGE) break;
        if (!k) { dst[o++] = '?'; i++; continue; }
        memcpy(dst + o, s + i, k);
        o += k, i += k;
    }
    dst[o] = '\0';
}

/* snprintf-style appender. */
typedef struct { char *p; size_t cap, len; } wbuf;

static void put(wbuf *b, const char *s, size_t n)
{
    if (b->len < b->cap) {
        size_t room = b->cap - b->len;
        memcpy(b->p + b->len, s, n < room ? n : room);
    }
    b->len += n;
}

static void putf_ll(wbuf *b, const char *pre, long long v)
{
    char t[64];
    int n = snprintf(t, sizeof t, "%s%lld", pre, v);
    put(b, t, (size_t)n);
}

/* JSON string of already-valid UTF-8; HTML-safe like ok_json_escape. */
static void put_jstr(wbuf *b, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    put(b, "\"", 1);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        char e[8];
        if (*p == '"' || *p == '\\') { e[0] = '\\'; e[1] = (char)*p; put(b, e, 2); }
        else if (*p < 0x20 || *p == '<' || *p == '>' || *p == '&' || *p == 0x7F) {
            memcpy(e, "\\u00", 4); e[4] = hex[*p >> 4]; e[5] = hex[*p & 15]; put(b, e, 6);
        } else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) {
            put(b, p[2] == 0xA8 ? "\\u2028" : "\\u2029", 6);
            p += 2;
        } else put(b, (const char *)p, 1);
    }
    put(b, "\"", 1);
}

static void put_job(wbuf *b, const ok_job *j) /* caller holds mu */
{
    putf_ll(b, "{\"id\":", j->id);
    put(b, ",\"kind\":", 8);
    put_jstr(b, j->kind);
    put(b, ",\"state\":\"", 10);
    put(b, st_name[j->state], strlen(st_name[j->state]));
    putf_ll(b, "\",\"done\":", (long long)j->done);
    putf_ll(b, ",\"total\":", (long long)j->total);
    put(b, ",\"message\":", 11);
    put_jstr(b, j->message);
    if (j->cancel && j->state < ST_DONE) put(b, ",\"cancelling\":true}", 19);
    else put(b, ",\"cancelling\":false}", 20);
}

/* ---- subscribers ---------------------------------------------------------- */

static int okj_pipe(int fds[2])
{
#if defined(__APPLE__)
    /* Darwin PIPE_BUF is 512 (< OK_JOBS_MAX_FRAME), so non-blocking pipe writes
     * may split frames. An AF_UNIX stream socketpair with SO_SNDLOWAT set to
     * OK_JOBS_MAX_FRAME and 64 KiB buffers gives atomic all-or-nothing frame
     * writes, SO_NOSIGPIPE suppresses SIGPIPE on closed readers, and ok_res_sse
     * accepts AF_UNIX stream sockets like pipes. */
    int fl, one = 1, buf = 65536, lowat = OK_JOBS_MAX_FRAME;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return -1;
    if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 || fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0 ||
        (fl = fcntl(fds[1], F_GETFL)) < 0 || fcntl(fds[1], F_SETFL, fl | O_NONBLOCK) != 0 ||
        setsockopt(fds[1], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) != 0 ||
        setsockopt(fds[0], SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf) != 0 ||
        setsockopt(fds[1], SOL_SOCKET, SO_SNDBUF, &buf, sizeof buf) != 0 ||
        setsockopt(fds[1], SOL_SOCKET, SO_SNDLOWAT, &lowat, sizeof lowat) != 0) {
        int e = errno;
        close(fds[0]);
        close(fds[1]);
        errno = e;
        return -1;
    }
    return 0;
#else
#if defined(__linux__)
    if (pipe2(fds, O_CLOEXEC) != 0) return -1;
#else
    if (pipe(fds) != 0) return -1;
    (void)fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);
#endif
    if (fcntl(fds[1], F_SETFL, fcntl(fds[1], F_GETFL) | O_NONBLOCK) != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
#ifdef F_SETNOSIGPIPE
    (void)fcntl(fds[1], F_SETNOSIGPIPE, 1);
#endif
    return 0;
#endif
}

/* Write one frame to every subscriber, dropping failed ones. SIGPIPE is
 * suppressed per-socket on Darwin (SO_NOSIGPIPE) or blocked on this thread
 * and consumed elsewhere so the process disposition is never touched.
 * Caller holds smu. */
static int fanout(ok_jobs *m, const char *frame, size_t n)
{
#if defined(__APPLE__)
    int sent = 0;
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) {
        ssize_t w;
        if (m->subs[i] < 0) continue;
        do w = write(m->subs[i], frame, n); while (w < 0 && errno == EINTR);
        if (w == (ssize_t)n) { sent++; continue; }
        close(m->subs[i]); /* EPIPE: reader gone; EAGAIN: reader too slow */
        m->subs[i] = -1;
    }
    return sent;
#else
    sigset_t pipe_set, old, pend;
    int sent = 0, raised = 0, was_pending;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, &old);
    sigemptyset(&pend);
    sigpending(&pend);
    was_pending = sigismember(&pend, SIGPIPE) == 1;
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) {
        ssize_t w;
        if (m->subs[i] < 0) continue;
        do w = write(m->subs[i], frame, n); while (w < 0 && errno == EINTR);
        if (w == (ssize_t)n) { sent++; continue; }
        if (w < 0 && errno == EPIPE) raised = 1;
        close(m->subs[i]); /* EPIPE: reader gone; EAGAIN: reader too slow */
        m->subs[i] = -1;
    }
    if (raised && !was_pending) {
        struct timespec zero = { 0, 0 };
        while (sigtimedwait(&pipe_set, NULL, &zero) < 0 && errno == EINTR) {}
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    return sent;
#endif
}

/* Free slots whose reader has closed its end: the write end of such a pipe
 * polls POLLERR/POLLHUP. Lets subscribe reclaim slots of disconnected clients
 * without waiting for the next write. Caller holds smu. */
static int reap_locked(ok_jobs *m)
{
    struct pollfd p[OK_JOBS_MAX_SUBSCRIBERS];
    int idx[OK_JOBS_MAX_SUBSCRIBERS], n = 0, freed = 0, r;
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++)
        if (m->subs[i] >= 0) {
            p[n].fd = m->subs[i];
#if defined(__APPLE__)
            p[n].events = POLLIN; /* Darwin requires an event mask to report POLLHUP */
#else
            p[n].events = 0; /* POLLERR/POLLHUP/POLLNVAL are always reported */
#endif
            p[n].revents = 0;
            idx[n++] = i;
        }
    do r = poll(p, (nfds_t)n, 0); while (r < 0 && errno == EINTR);
    for (int k = 0; r > 0 && k < n; k++)
        if (p[k].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            if (!(p[k].revents & POLLNVAL)) close(m->subs[idx[k]]);
            m->subs[idx[k]] = -1;
            freed++;
        }
    return freed;
}

/* Frame "id: N\nevent: E\ndata: D\n\n" and fan it out. Caller holds smu. */
static int emit_locked(ok_jobs *m, const char *event, const char *data, size_t dlen)
{
    char frame[OK_JOBS_MAX_FRAME];
    int n = snprintf(frame, sizeof frame, "id: %lld\nevent: %s\ndata: ", m->next_event, event);
    if (n < 0 || (size_t)n + dlen + 2 > sizeof frame) { errno = EMSGSIZE; return -1; }
    memcpy(frame + n, data, dlen);
    memcpy(frame + n + dlen, "\n\n", 2);
    m->next_event++;
    return fanout(m, frame, (size_t)n + dlen + 2);
}

static void emit_job(ok_jobs *m, ok_job *j) /* caller holds mu */
{
    char data[OK_JOBS_MAX_FRAME];
    wbuf b = { data, sizeof data, 0 };
    put_job(&b, j);
    j->last_emit_ms = now_ms();
    if (j->dirty) { /* this event carries the pending values */
        for (ok_job **pp = &m->dirty; *pp; pp = &(*pp)->dnext)
            if (*pp == j) { *pp = j->dnext; break; }
        j->dirty = 0;
        j->dnext = NULL;
    }
    if (b.len >= sizeof data) return; /* cannot happen: fields are bounded */
    pthread_mutex_lock(&m->smu);
    (void)emit_locked(m, "job", data, b.len);
    pthread_mutex_unlock(&m->smu);
}

/* Emit dirty jobs whose throttle gap has elapsed (each emit unlinks its job,
 * so a job still gets at most one progress event per gap). Returns the
 * earliest remaining due time in now_ms() units, or -1. Caller holds mu. */
static long long flush_dirty_locked(ok_jobs *m, long long now)
{
    long long next = -1;
    for (ok_job **pp = &m->dirty; *pp;) {
        ok_job *j = *pp;
        long long due = j->last_emit_ms + OK_JOBS_PROGRESS_MS;
        if (due <= now) { emit_job(m, j); continue; } /* *pp is now j->dnext */
        if (next < 0 || due < next) next = due;
        pp = &j->dnext;
    }
    return next;
}

/* Heartbeat + progress flush timer. */
static void *hb_main(void *p)
{
    ok_jobs *m = p;
    static const char beat[] = ": heartbeat\n\n";
    long long next_beat = now_ms() + OK_JOBS_HEARTBEAT_MS;
    for (;;) {
        pthread_mutex_lock(&m->mu);
        long long due = flush_dirty_locked(m, now_ms());
        pthread_mutex_unlock(&m->mu);
        pthread_mutex_lock(&m->smu);
        if (m->hb_stop) { pthread_mutex_unlock(&m->smu); break; }
        if (!m->kick) {
            long long wake = due >= 0 && due < next_beat ? due : next_beat;
#if defined(__APPLE__)
            long long wait_ms = wake - now_ms();
            if (wait_ms > 0) {
                struct timespec rel = { (time_t)(wait_ms / 1000), (long)(wait_ms % 1000) * 1000000L };
                (void)pthread_cond_timedwait_relative_np(&m->hb_cv, &m->smu, &rel);
            }
#else
            struct timespec ts = { (time_t)(wake / 1000), (long)(wake % 1000) * 1000000L };
            (void)pthread_cond_timedwait(&m->hb_cv, &m->smu, &ts); /* any wakeup re-plans */
#endif
        }
        m->kick = 0;
        long long now = now_ms();
        if (!m->hb_stop && now >= next_beat) {
            (void)fanout(m, beat, sizeof beat - 1);
            next_beat = now + OK_JOBS_HEARTBEAT_MS;
        }
        pthread_mutex_unlock(&m->smu);
    }
    return NULL;
}

int ok_jobs_subscribe(ok_jobs *m)
{
    int fds[2], slot = -1, njobs = 0;
    if (!m) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&m->mu);
    if (m->stopping) { pthread_mutex_unlock(&m->mu); errno = ECANCELED; return -1; }
    for (ok_job *j = m->head; j; j = j->next) njobs++;
    pthread_mutex_lock(&m->smu);
    for (int pass = 0; pass < 2 && slot < 0; pass++) {
        if (pass && !reap_locked(m)) break; /* full: reclaim disconnected readers */
        for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS && slot < 0; i++)
            if (m->subs[i] < 0) slot = i;
    }
    if (slot < 0) { errno = EAGAIN; goto fail; }
    if (OKJ_PIPE(fds) != 0) goto fail;
    char data[64];
    int n = snprintf(data, sizeof data, "{\"jobs\":%d}", njobs);
    /* Write "ready" to this pipe alone, with the next shared event id. */
    char frame[128];
    int fn = snprintf(frame, sizeof frame, "id: %lld\nevent: ready\ndata: %.*s\n\n",
                      m->next_event, n, data);
    if (write(fds[1], frame, (size_t)fn) != fn) {
        int e = errno;
        close(fds[0]);
        close(fds[1]);
        errno = e ? e : EIO;
        goto fail;
    }
    m->next_event++;
    m->subs[slot] = fds[1];
    pthread_mutex_unlock(&m->smu);
    pthread_mutex_unlock(&m->mu);
    return fds[0];
fail:
    pthread_mutex_unlock(&m->smu);
    pthread_mutex_unlock(&m->mu);
    return -1;
}

int ok_jobs_publish(ok_jobs *m, const char *event, const char *json)
{
    int r;
    if (!m || !name_ok(event) || !json || strpbrk(json, "\r\n")) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&m->smu);
    r = emit_locked(m, event, json, strlen(json));
    pthread_mutex_unlock(&m->smu);
    return r;
}

/* ---- jobs ----------------------------------------------------------------- */

/* Mark j finished (destroy already ran), publish, trim history. Holds mu. */
static void finish_locked(ok_jobs *m, ok_job *j, int state)
{
    j->state = state;
    m->unfinished--;
    j->tnext = NULL;
    if (m->ttail) m->ttail->tnext = j; else m->thead = j;
    m->ttail = j;
    m->nfinished++;
    emit_job(m, j);
    while (m->nfinished > m->capacity) { /* evict oldest finished job */
        ok_job *old = m->thead;
        m->thead = old->tnext;
        if (!m->thead) m->ttail = NULL;
        m->nfinished--;
        if (old->prev) old->prev->next = old->next; else m->head = old->next;
        if (old->next) old->next->prev = old->prev; else m->tail = old->prev;
        free(old);
    }
}

static void *worker_main(void *p)
{
    ok_jobs *m = p;
    pthread_mutex_lock(&m->mu);
    for (;;) {
        while (!m->stopping && !m->qhead) pthread_cond_wait(&m->cv, &m->mu);
        ok_job *j = m->qhead;
        if (!j) break; /* stopping and nothing queued */
        m->qhead = j->qnext;
        if (!m->qhead) m->qtail = NULL;
        j->state = ST_RUNNING;
        emit_job(m, j);
        pthread_mutex_unlock(&m->mu);
        int rc = j->fn(j, j->arg);
        if (j->destroy) j->destroy(j->arg);
        pthread_mutex_lock(&m->mu);
        finish_locked(m, j, rc == 0 ? ST_DONE : (j->cancel || m->stopping) ? ST_CANCELLED : ST_FAILED);
    }
    pthread_mutex_unlock(&m->mu);
    return NULL;
}

/* Undo a partially built manager; threads[0..started) are running. */
static void teardown(ok_jobs *m, unsigned started, int locks)
{
    if (locks) {
        pthread_mutex_lock(&m->mu);
        m->stopping = 1;
        pthread_cond_broadcast(&m->cv);
        pthread_mutex_unlock(&m->mu);
        for (unsigned i = 0; i < started; i++) pthread_join(m->threads[i], NULL);
        if (m->hb_started) {
            pthread_mutex_lock(&m->smu);
            m->hb_stop = 1;
            pthread_cond_signal(&m->hb_cv);
            pthread_mutex_unlock(&m->smu);
            pthread_join(m->hb_thread, NULL);
        }
        pthread_cond_destroy(&m->hb_cv);
        pthread_cond_destroy(&m->cv);
        pthread_mutex_destroy(&m->smu);
        pthread_mutex_destroy(&m->mu);
    }
    free(m->threads);
    free(m);
}

ok_jobs *ok_jobs_new(unsigned workers, unsigned capacity)
{
    ok_jobs *m;
#if !defined(__APPLE__)
    pthread_condattr_t ca;
#endif
    int e;
    if (workers < 1 || workers > OK_JOBS_MAX_WORKERS || capacity < 1 || capacity > OK_JOBS_MAX_CAPACITY) {
        errno = EINVAL;
        return NULL;
    }
    if (!(m = OKJ_ALLOC(sizeof *m)) || !(m->threads = OKJ_ALLOC(workers * sizeof *m->threads))) {
        if (m) free(m);
        errno = ENOMEM;
        return NULL;
    }
    m->capacity = capacity;
    m->next_id = 1;
    m->next_event = 1;
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) m->subs[i] = -1;
#if defined(__APPLE__)
    if ((e = pthread_mutex_init(&m->mu, NULL)) != 0) goto fail_nolocks;
    if ((e = pthread_mutex_init(&m->smu, NULL)) != 0) {
        pthread_mutex_destroy(&m->mu);
        goto fail_nolocks;
    }
    if ((e = pthread_cond_init(&m->cv, NULL)) != 0) {
        pthread_mutex_destroy(&m->smu);
        pthread_mutex_destroy(&m->mu);
        goto fail_nolocks;
    }
    if ((e = pthread_cond_init(&m->hb_cv, NULL)) != 0) {
        pthread_cond_destroy(&m->cv);
        pthread_mutex_destroy(&m->smu);
        pthread_mutex_destroy(&m->mu);
        goto fail_nolocks;
    }
#else
    if ((e = pthread_condattr_init(&ca)) != 0) goto fail_nolocks;
    if ((e = pthread_condattr_setclock(&ca, CLOCK_MONOTONIC)) != 0 ||
        (e = pthread_mutex_init(&m->mu, NULL)) != 0) {
        pthread_condattr_destroy(&ca);
        goto fail_nolocks;
    }
    if ((e = pthread_mutex_init(&m->smu, NULL)) != 0) {
        pthread_mutex_destroy(&m->mu);
        pthread_condattr_destroy(&ca);
        goto fail_nolocks;
    }
    if ((e = pthread_cond_init(&m->cv, NULL)) != 0) {
        pthread_mutex_destroy(&m->smu);
        pthread_mutex_destroy(&m->mu);
        pthread_condattr_destroy(&ca);
        goto fail_nolocks;
    }
    if ((e = pthread_cond_init(&m->hb_cv, &ca)) != 0) {
        pthread_cond_destroy(&m->cv);
        pthread_mutex_destroy(&m->smu);
        pthread_mutex_destroy(&m->mu);
        pthread_condattr_destroy(&ca);
        goto fail_nolocks;
    }
    pthread_condattr_destroy(&ca);
#endif
    for (m->nthreads = 0; m->nthreads < workers; m->nthreads++)
        if ((e = OKJ_THREAD_CREATE(&m->threads[m->nthreads], NULL, worker_main, m)) != 0) {
            teardown(m, m->nthreads, 1);
            errno = e;
            return NULL;
        }
    if ((e = OKJ_THREAD_CREATE(&m->hb_thread, NULL, hb_main, m)) != 0) {
        teardown(m, m->nthreads, 1);
        errno = e;
        return NULL;
    }
    m->hb_started = 1;
    return m;
fail_nolocks:
    teardown(m, 0, 0);
    errno = e;
    return NULL;
}

void ok_jobs_free(ok_jobs *m)
{
    ok_job *detached = NULL, **tailp = &detached;
    if (!m) return;
    pthread_mutex_lock(&m->mu);
    m->stopping = 1;
    while (m->qhead) { /* detach queued jobs; they never run */
        ok_job *j = m->qhead;
        m->qhead = j->qnext;
        j->cancel = 1;
        j->qnext = NULL;
        *tailp = j;
        tailp = &j->qnext;
    }
    m->qtail = NULL;
    for (ok_job *j = m->head; j; j = j->next)
        if (j->state == ST_RUNNING && !j->cancel) {
            j->cancel = 1;
            emit_job(m, j); /* "cancelling":true */
        }
    pthread_cond_broadcast(&m->cv);
    pthread_mutex_unlock(&m->mu);
    while (detached) {
        ok_job *j = detached;
        detached = j->qnext;
        if (j->destroy) j->destroy(j->arg);
        pthread_mutex_lock(&m->mu);
        finish_locked(m, j, ST_CANCELLED);
        pthread_mutex_unlock(&m->mu);
    }
    for (unsigned i = 0; i < m->nthreads; i++) pthread_join(m->threads[i], NULL);
    pthread_mutex_lock(&m->smu);
    m->hb_stop = 1;
    pthread_cond_signal(&m->hb_cv);
    pthread_mutex_unlock(&m->smu);
    pthread_join(m->hb_thread, NULL);
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++)
        if (m->subs[i] >= 0) close(m->subs[i]);
    for (ok_job *j = m->head, *n; j; j = n) {
        n = j->next;
        free(j);
    }
    pthread_cond_destroy(&m->hb_cv);
    pthread_cond_destroy(&m->cv);
    pthread_mutex_destroy(&m->smu);
    pthread_mutex_destroy(&m->mu);
    free(m->threads);
    free(m);
}

long long ok_jobs_submit(ok_jobs *m, const char *kind, int (*fn)(ok_job *, void *), void *arg,
                         void (*destroy)(void *))
{
    ok_job *j;
    if (!m || !fn || !name_ok(kind)) { errno = EINVAL; return -1; }
    if (!(j = OKJ_ALLOC(sizeof *j))) { errno = ENOMEM; return -1; }
    j->mgr = m;
    j->fn = fn;
    j->arg = arg;
    j->destroy = destroy;
    memcpy(j->kind, kind, strlen(kind) + 1);
    pthread_mutex_lock(&m->mu);
    if (m->stopping || m->unfinished >= m->capacity) {
        int e = m->stopping ? ECANCELED : EAGAIN;
        pthread_mutex_unlock(&m->mu);
        free(j);
        errno = e;
        return -1;
    }
    j->id = m->next_id++;
    j->state = ST_QUEUED;
    m->unfinished++;
    j->prev = m->tail;
    if (m->tail) m->tail->next = j; else m->head = j;
    m->tail = j;
    if (m->qtail) m->qtail->qnext = j; else m->qhead = j;
    m->qtail = j;
    emit_job(m, j);
    pthread_cond_signal(&m->cv);
    long long id = j->id; /* j may finish and be evicted once mu is released */
    pthread_mutex_unlock(&m->mu);
    return id;
}

static ok_job *find_locked(ok_jobs *m, long long id)
{
    for (ok_job *j = m->tail; j; j = j->prev) /* recent jobs are looked up most */
        if (j->id == id) return j;
    return NULL;
}

int ok_jobs_cancel(ok_jobs *m, long long id)
{
    ok_job *j;
    if (!m || id <= 0) { errno = m ? ENOENT : EINVAL; return -1; }
    pthread_mutex_lock(&m->mu);
    if (!(j = find_locked(m, id))) { pthread_mutex_unlock(&m->mu); errno = ENOENT; return -1; }
    if (j->state >= ST_DONE) { pthread_mutex_unlock(&m->mu); errno = EALREADY; return -1; }
    if (j->cancel) { pthread_mutex_unlock(&m->mu); return 0; }
    j->cancel = 1;
    if (j->state == ST_RUNNING) { /* publish "cancelling":true now, unthrottled */
        emit_job(m, j);
        pthread_mutex_unlock(&m->mu);
        return 0;
    }
    /* Queued: unlink from the run queue; this thread finishes it. */
    for (ok_job **pp = &m->qhead, *prev = NULL; *pp; prev = *pp, pp = &(*pp)->qnext)
        if (*pp == j) {
            *pp = j->qnext;
            if (m->qtail == j) m->qtail = prev;
            break;
        }
    pthread_mutex_unlock(&m->mu);
    if (j->destroy) j->destroy(j->arg);
    pthread_mutex_lock(&m->mu);
    finish_locked(m, j, ST_CANCELLED);
    pthread_mutex_unlock(&m->mu);
    return 0;
}

int ok_job_cancelled(ok_job *j)
{
    int c;
    if (!j) return 0;
    pthread_mutex_lock(&j->mgr->mu);
    c = j->cancel || j->mgr->stopping;
    pthread_mutex_unlock(&j->mgr->mu);
    return c;
}

void ok_job_progress(ok_job *j, unsigned done, unsigned total, const char *message)
{
    if (!j) return;
    pthread_mutex_lock(&j->mgr->mu);
    if (total && done > total) done = total;
    int changed = j->done != done || j->total != total;
    j->done = done;
    j->total = total;
    if (message) {
        char tmp[OK_JOBS_MAX_MESSAGE + 1];
        set_message(tmp, message);
        changed |= strcmp(tmp, j->message) != 0;
        memcpy(j->message, tmp, sizeof tmp);
    }
    ok_jobs *m = j->mgr;
    if (changed && ((total && done == total) || now_ms() - j->last_emit_ms >= OK_JOBS_PROGRESS_MS)) {
        emit_job(m, j);
    } else if (changed && !j->dirty) { /* throttled: the timer delivers it later */
        j->dirty = 1;
        j->dnext = m->dirty;
        m->dirty = j;
        pthread_mutex_lock(&m->smu);
        m->kick = 1;
        pthread_cond_signal(&m->hb_cv);
        pthread_mutex_unlock(&m->smu);
    }
    pthread_mutex_unlock(&m->mu);
}

long long ok_job_id(ok_job *j) { return j ? j->id : -1; }

int ok_jobs_json(ok_jobs *m, long long id, char *out, size_t cap)
{
    wbuf b = { out, cap, 0 };
    if (!m || !out || id < 0) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&m->mu);
    if (id == 0) {
        put(&b, "{\"jobs\":[", 9);
        for (ok_job *j = m->head; j; j = j->next) {
            if (j != m->head) put(&b, ",", 1);
            put_job(&b, j);
        }
        put(&b, "]}", 2);
    } else {
        ok_job *j = find_locked(m, id);
        if (!j) { pthread_mutex_unlock(&m->mu); errno = ENOENT; if (cap) out[0] = '\0'; return -1; }
        put_job(&b, j);
    }
    pthread_mutex_unlock(&m->mu);
    if (b.len >= cap) {
        if (cap) out[0] = '\0';
        errno = ENOSPC;
        return -1;
    }
    out[b.len] = '\0';
    return 0;
}
