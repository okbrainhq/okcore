/* ok/jobs tests: lifecycle, failure, cancellation, history bounds, stop,
 * SSE fan-out (ready, ordering, monotonic ids, heartbeat, slow/closed
 * readers, SIGPIPE, slot reclaim), throttled-progress flush, "cancelling",
 * concurrency stress and allocation/thread/pipe rollback.
 * White-box: includes src/jobs.c with test hooks, so it builds standalone:
 *   cc -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -Iinclude tests/test_jobs.c
 * Prints "ok N - name"; exit status 0 iff all pass. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* as src/jobs.c, which is included below */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* as src/jobs.c, which is included below */
#endif
#include <stdatomic.h>
#include <stddef.h>
#include <pthread.h>

static void *t_alloc(size_t n);
static int t_thread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
static int t_pipe(int fds[2]);
/* Runtime knobs: set only while no manager exists (thread creation orders it). */
static long g_hb_ms = 50, g_progress_ms = 0;
#define OK_JOBS_HEARTBEAT_MS g_hb_ms
#define OK_JOBS_PROGRESS_MS g_progress_ms
#define OKJ_ALLOC(n) t_alloc(n)
#define OKJ_THREAD_CREATE t_thread_create
#define OKJ_PIPE t_pipe
#include "../src/jobs.c"

#include <poll.h>

static atomic_int g_alloc_fail_at, g_alloc_calls, g_thr_fail_at, g_thr_calls, g_pipe_fail;

static void *t_alloc(size_t n)
{
    int at = atomic_load(&g_alloc_fail_at);
    if (at && atomic_fetch_add(&g_alloc_calls, 1) + 1 == at) return NULL;
    return calloc(1, n);
}

static int t_thread_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *p)
{
    int at = atomic_load(&g_thr_fail_at);
    if (at && atomic_fetch_add(&g_thr_calls, 1) + 1 == at) return EAGAIN;
    return pthread_create(t, a, f, p);
}

static int t_pipe(int fds[2])
{
    if (atomic_load(&g_pipe_fail)) { errno = EMFILE; return -1; }
    return okj_pipe(fds);
}

static int g_run, g_fail;
static pthread_mutex_t g_check_mu = PTHREAD_MUTEX_INITIALIZER;

#define CHECK(name, cond)                                                     \
    do {                                                                      \
        int ok_ = (cond);                                                     \
        pthread_mutex_lock(&g_check_mu);                                      \
        g_run++;                                                              \
        if (!ok_) g_fail++;                                                   \
        printf("%s %d - %s\n", ok_ ? "ok" : "not ok", g_run, (name));         \
        if (!ok_) printf("#   at %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
        fflush(stdout);                                                       \
        pthread_mutex_unlock(&g_check_mu);                                    \
    } while (0)

static void msleep(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

/* ---- job bodies ------------------------------------------------------------ */

static atomic_int g_destroyed, g_ran;
static void count_destroy(void *arg) { (void)arg; atomic_fetch_add(&g_destroyed, 1); }

static int job_ok(ok_job *j, void *arg)
{
    (void)arg;
    atomic_fetch_add(&g_ran, 1);
    ok_job_progress(j, 1, 2, "half");
    ok_job_progress(j, 9, 2, "all \"done\" <ok>\n");
    return 0;
}

static int job_fail(ok_job *j, void *arg) { (void)j; (void)arg; atomic_fetch_add(&g_ran, 1); return 7; }

static int job_until_cancel(ok_job *j, void *arg)
{
    (void)arg;
    atomic_fetch_add(&g_ran, 1);
    while (!ok_job_cancelled(j)) msleep(1);
    return -1;
}

/* Gate: job blocks until opened. */
static pthread_mutex_t g_gate_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_gate_cv = PTHREAD_COND_INITIALIZER;
static int g_gate_open;
static void gate_set(int open)
{
    pthread_mutex_lock(&g_gate_mu);
    g_gate_open = open;
    pthread_cond_broadcast(&g_gate_cv);
    pthread_mutex_unlock(&g_gate_mu);
}
static int job_gate(ok_job *j, void *arg)
{
    (void)j; (void)arg;
    atomic_fetch_add(&g_ran, 1);
    pthread_mutex_lock(&g_gate_mu);
    while (!g_gate_open) pthread_cond_wait(&g_gate_cv, &g_gate_mu);
    pthread_mutex_unlock(&g_gate_mu);
    return 0;
}

static int job_ignore_cancel(ok_job *j, void *arg)
{
    (void)arg;
    while (!ok_job_cancelled(j)) msleep(1);
    return 0;
}

/* ---- helpers --------------------------------------------------------------- */

static int state_is(ok_jobs *m, long long id, const char *state)
{
    char buf[1024], want[64];
    snprintf(want, sizeof want, "\"state\":\"%s\"", state);
    return ok_jobs_json(m, id, buf, sizeof buf) == 0 && strstr(buf, want) != NULL;
}

static int wait_state(ok_jobs *m, long long id, const char *state)
{
    for (int i = 0; i < 3000; i++) {
        if (state_is(m, id, state)) return 1;
        msleep(1);
    }
    return 0;
}

/* Read from fd into buf until needle appears, EOF or ~2s. Returns bytes. */
static size_t read_until(int fd, char *buf, size_t cap, size_t have, const char *needle, int *eof)
{
    *eof = 0;
    for (int i = 0; i < 200 && have + 1 < cap; i++) {
        buf[have] = '\0';
        if (needle && strstr(buf, needle)) break;
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 10) <= 0) continue;
        ssize_t r = read(fd, buf + have, cap - 1 - have);
        if (r == 0) { *eof = 1; break; }
        if (r > 0) have += (size_t)r;
    }
    buf[have] = '\0';
    return have;
}

/* All frames whole and "id:" values strictly increasing. Returns frame count
 * or -1. Heartbeat comments are skipped. */
static int frames_ok(const char *s, long long *last)
{
    int n = 0;
    while (*s) {
        const char *end = strstr(s, "\n\n");
        if (!end) return -1;
        if (s[0] != ':') {
            long long id;
            if (sscanf(s, "id: %lld", &id) != 1 || id <= *last) return -1;
            if (!strstr(s, "\nevent: ") || !strstr(s, "\ndata: ")) return -1;
            *last = id;
            n++;
        }
        s = end + 2;
    }
    return n;
}

static int unfinished(ok_jobs *m)
{
    pthread_mutex_lock(&m->mu);
    int u = (int)m->unfinished;
    pthread_mutex_unlock(&m->mu);
    return u;
}

/* ---- tests ----------------------------------------------------------------- */

static void test_args(void)
{
    char buf[256];
    errno = 0;
    CHECK("new rejects 0 workers", !ok_jobs_new(0, 4) && errno == EINVAL);
    CHECK("new rejects 0 capacity", !ok_jobs_new(1, 0) && errno == EINVAL);
    CHECK("new rejects too many workers", !ok_jobs_new(OK_JOBS_MAX_WORKERS + 1, 4) && errno == EINVAL);
    ok_jobs *m = ok_jobs_new(1, 4);
    CHECK("new", m != NULL);
    CHECK("submit NULL fn", ok_jobs_submit(m, "k", NULL, NULL, NULL) == -1 && errno == EINVAL);
    CHECK("submit empty kind", ok_jobs_submit(m, "", job_ok, NULL, NULL) == -1 && errno == EINVAL);
    CHECK("submit bad kind", ok_jobs_submit(m, "a b", job_ok, NULL, NULL) == -1 && errno == EINVAL);
    char longk[OK_JOBS_MAX_KIND + 2];
    memset(longk, 'k', sizeof longk - 1);
    longk[sizeof longk - 1] = '\0';
    CHECK("submit long kind", ok_jobs_submit(m, longk, job_ok, NULL, NULL) == -1 && errno == EINVAL);
    longk[OK_JOBS_MAX_KIND] = '\0';
    long long id = ok_jobs_submit(m, longk, job_ok, NULL, NULL);
    CHECK("submit max kind", id == 1 && wait_state(m, id, "done"));
    CHECK("json unknown id", ok_jobs_json(m, 99, buf, sizeof buf) == -1 && errno == ENOENT);
    CHECK("json negative id", ok_jobs_json(m, -1, buf, sizeof buf) == -1 && errno == EINVAL);
    CHECK("json small cap", ok_jobs_json(m, 0, buf, 10) == -1 && errno == ENOSPC && buf[0] == '\0');
    CHECK("cancel unknown", ok_jobs_cancel(m, 42) == -1 && errno == ENOENT);
    CHECK("cancel finished", ok_jobs_cancel(m, id) == -1 && errno == EALREADY);
    CHECK("publish bad event", ok_jobs_publish(m, "a\nb", "{}") == -1 && errno == EINVAL);
    CHECK("publish newline data", ok_jobs_publish(m, "x", "{\n}") == -1 && errno == EINVAL);
    CHECK("publish NULL data", ok_jobs_publish(m, "x", NULL) == -1 && errno == EINVAL);
    char big[OK_JOBS_MAX_FRAME];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    CHECK("publish oversize", ok_jobs_publish(m, "x", big) == -1 && errno == EMSGSIZE);
    CHECK("publish no subscribers", ok_jobs_publish(m, "x", "{}") == 0);
    ok_jobs_free(m);
    ok_jobs_free(NULL);
}

static void test_lifecycle(void)
{
    char buf[2048];
    atomic_store(&g_destroyed, 0);
    ok_jobs *m = ok_jobs_new(2, 8);
    long long a = ok_jobs_submit(m, "ok", job_ok, NULL, count_destroy);
    long long b = ok_jobs_submit(m, "fail", job_fail, NULL, count_destroy);
    CHECK("ids increase", a == 1 && b == 2);
    CHECK("done state", wait_state(m, a, "done"));
    CHECK("failed state", wait_state(m, b, "failed"));
    ok_jobs_json(m, a, buf, sizeof buf);
    CHECK("single json", strcmp(buf, "{\"id\":1,\"kind\":\"ok\",\"state\":\"done\",\"done\":2,\"total\":2,"
                                     "\"message\":\"all \\\"done\\\" \\u003cok\\u003e\\u000a\",\"cancelling\":false}") == 0);
    CHECK("list json", ok_jobs_json(m, 0, buf, sizeof buf) == 0 && strncmp(buf, "{\"jobs\":[{\"id\":1,", 17) == 0 &&
                           strstr(buf, "},{\"id\":2,\"kind\":\"fail\",\"state\":\"failed\"") && !strcmp(buf + strlen(buf) - 2, "]}"));
    CHECK("destroy once each", atomic_load(&g_destroyed) == 2);
    ok_jobs_free(m);
    CHECK("free keeps destroy count", atomic_load(&g_destroyed) == 2);
}

static int job_bad_message(ok_job *j, void *arg)
{
    (void)arg;
    char msg[400];
    memset(msg, 'a', sizeof msg - 1);
    msg[sizeof msg - 1] = '\0';
    msg[0] = (char)0xFF;                       /* invalid -> '?' */
    memcpy(msg + 253, "\xE2\x82\xAC", 3);       /* euro straddling the 255 limit */
    ok_job_progress(j, 0, 0, msg);
    return 0;
}

static void test_message(void)
{
    char buf[2048];
    ok_jobs *m = ok_jobs_new(1, 2);
    long long id = ok_jobs_submit(m, "msg", job_bad_message, NULL, NULL);
    CHECK("message job", wait_state(m, id, "done"));
    ok_jobs_json(m, id, buf, sizeof buf);
    char *msg = strstr(buf, "\"message\":\"");
    size_t len = msg ? strcspn(msg + 11, "\"") : 0;
    CHECK("message sanitized+truncated", msg && msg[11] == '?' && len == 253 && !strstr(buf, "\xE2"));
    ok_jobs_free(m);
}

static void test_capacity_and_cancel(void)
{
    int owned = 5;
    atomic_store(&g_destroyed, 0);
    atomic_store(&g_ran, 0);
    gate_set(0);
    ok_jobs *m = ok_jobs_new(1, 2);
    long long a = ok_jobs_submit(m, "gate", job_gate, NULL, count_destroy);
    CHECK("gate running", wait_state(m, a, "running"));
    long long b = ok_jobs_submit(m, "queued", job_ok, NULL, count_destroy);
    CHECK("second queued", b > 0 && state_is(m, b, "queued"));
    errno = 0;
    CHECK("full -> EAGAIN", ok_jobs_submit(m, "x", job_ok, &owned, count_destroy) == -1 && errno == EAGAIN);
    CHECK("failed submit does not destroy", atomic_load(&g_destroyed) == 0 && owned == 5);
    CHECK("cancel queued", ok_jobs_cancel(m, b) == 0);
    CHECK("queued now cancelled", state_is(m, b, "cancelled") && atomic_load(&g_destroyed) == 1);
    CHECK("cancel again", ok_jobs_cancel(m, b) == -1 && errno == EALREADY);
    long long c = ok_jobs_submit(m, "after", job_fail, NULL, count_destroy);
    CHECK("slot freed by cancel", c > 0);
    gate_set(1);
    CHECK("gate done", wait_state(m, a, "done"));
    CHECK("next failed", wait_state(m, c, "failed"));
    CHECK("cancelled never ran", atomic_load(&g_ran) == 2);

    long long d = ok_jobs_submit(m, "loop", job_until_cancel, NULL, count_destroy);
    CHECK("loop running", wait_state(m, d, "running"));
    CHECK("cancel running", ok_jobs_cancel(m, d) == 0 && ok_jobs_cancel(m, d) == 0);
    CHECK("running -> cancelled", wait_state(m, d, "cancelled"));
    long long e = ok_jobs_submit(m, "ign", job_ignore_cancel, NULL, count_destroy);
    CHECK("ignore running", wait_state(m, e, "running") && ok_jobs_cancel(m, e) == 0);
    CHECK("returned 0 after cancel -> done", wait_state(m, e, "done"));
    CHECK("destroy count", atomic_load(&g_destroyed) == 5);
    ok_jobs_free(m);
}

static void test_history(void)
{
    char buf[8192];
    gate_set(0);
    ok_jobs *m = ok_jobs_new(2, 3);
    long long last = 0;
    for (int i = 0; i < 10; i++) {
        last = ok_jobs_submit(m, "h", job_fail, NULL, NULL);
        wait_state(m, last, "failed");
    }
    CHECK("old evicted", ok_jobs_json(m, 1, buf, sizeof buf) == -1 && errno == ENOENT);
    CHECK("cancel evicted", ok_jobs_cancel(m, 1) == -1 && errno == ENOENT);
    ok_jobs_json(m, 0, buf, sizeof buf);
    int n = 0;
    for (char *p = buf; (p = strstr(p, "\"id\":")); p++) n++;
    CHECK("history bounded to capacity", n == 3 && state_is(m, last, "failed"));
    long long g1 = ok_jobs_submit(m, "g", job_gate, NULL, NULL);
    long long g2 = ok_jobs_submit(m, "g", job_gate, NULL, NULL);
    long long g3 = ok_jobs_submit(m, "g", job_gate, NULL, NULL);
    long long g4 = ok_jobs_submit(m, "g", job_gate, NULL, NULL);
    CHECK("unfinished bounded", g3 > 0 && g4 == -1 && errno == EAGAIN);
    ok_jobs_json(m, 0, buf, sizeof buf);
    n = 0;
    for (char *p = buf; (p = strstr(p, "\"id\":")); p++) n++;
    CHECK("unfinished kept alongside history", n == 6 && wait_state(m, g1, "running") && wait_state(m, g2, "running") && state_is(m, g3, "queued"));
    gate_set(1);
    CHECK("gated done", wait_state(m, g3, "done"));
    ok_jobs_free(m);
}

static void test_stop(void)
{
    atomic_store(&g_destroyed, 0);
    atomic_store(&g_ran, 0);
    ok_jobs *m = ok_jobs_new(2, 16);
    int fd = ok_jobs_subscribe(m);
    long long r1 = ok_jobs_submit(m, "r", job_until_cancel, NULL, count_destroy);
    long long r2 = ok_jobs_submit(m, "r", job_until_cancel, NULL, count_destroy);
    for (int i = 0; i < 10; i++) ok_jobs_submit(m, "q", job_ok, NULL, count_destroy);
    CHECK("both running", wait_state(m, r1, "running") && wait_state(m, r2, "running"));
    ok_jobs_free(m);
    CHECK("free destroys every arg once", atomic_load(&g_destroyed) == 12);
    CHECK("queued never ran", atomic_load(&g_ran) == 2);
    static char buf[65536];
    int eof;
    size_t n = read_until(fd, buf, sizeof buf, 0, NULL, &eof);
    long long lastid = 0;
    CHECK("subscriber EOF after free", eof && n > 0);
    CHECK("stream frames whole", frames_ok(buf, &lastid) > 0 && strstr(buf, "\"state\":\"cancelled\""));
    close(fd);
}

static ok_jobs *g_nest_m;
static atomic_llong g_nest_rc;
static int job_nested(ok_job *j, void *arg)
{
    (void)arg;
    while (!ok_job_cancelled(j)) msleep(1);
    errno = 0;
    long long rc = ok_jobs_submit(g_nest_m, "late", job_ok, NULL, NULL);
    atomic_store(&g_nest_rc, rc == -1 && errno == ECANCELED ? 1 : 0);
    return 0;
}

static void test_submit_during_stop(void)
{
    g_nest_m = ok_jobs_new(1, 2);
    long long id = ok_jobs_submit(g_nest_m, "n", job_nested, NULL, NULL);
    CHECK("nested running", wait_state(g_nest_m, id, "running"));
    ok_jobs_free(g_nest_m);
    CHECK("submit while stopping -> ECANCELED", atomic_load(&g_nest_rc) == 1);
}

static void test_events(void)
{
    static char buf[65536];
    int eof;
    ok_jobs *m = ok_jobs_new(1, 4);
    ok_jobs_submit(m, "pre", job_fail, NULL, NULL);
    wait_state(m, 1, "failed");
    int fd = ok_jobs_subscribe(m);
    CHECK("subscribe fd", fd >= 0);
    size_t n = read_until(fd, buf, sizeof buf, 0, "\n\n", &eof);
    long long ready_id = 0;
    CHECK("ready first", n > 0 && sscanf(buf, "id: %lld", &ready_id) == 1 &&
                             strstr(buf, "\nevent: ready\ndata: {\"jobs\":1}\n\n"));
    long long id = ok_jobs_submit(m, "ev", job_ok, NULL, NULL);
    n = read_until(fd, buf, sizeof buf, n, "\"state\":\"done\"", &eof);
    char *q = strstr(buf, "\"state\":\"queued\""), *r = strstr(buf, "\"state\":\"running\""),
         *p = strstr(buf, "\"message\":\"half\""), *d = strstr(buf, "\"state\":\"done\"");
    CHECK("job events in order", id > 0 && q && r && p && d && q < r && r < p && p < d);
    CHECK("custom publish delivered", ok_jobs_publish(m, "note", "{\"x\":1}") == 1);
    n = read_until(fd, buf, sizeof buf, n, "event: note\ndata: {\"x\":1}\n\n", &eof);
    long long last = 0;
    CHECK("ids monotonic, frames whole", strstr(buf, "event: note") && frames_ok(buf, &last) >= 5);
    n = read_until(fd, buf, sizeof buf, n, ": heartbeat\n\n", &eof);
    CHECK("heartbeat", strstr(buf, ": heartbeat\n\n") != NULL);
    close(fd);
    ok_jobs_free(m);
}

static void test_subscriber_limits(void)
{
    int fds[OK_JOBS_MAX_SUBSCRIBERS];
    ok_jobs *m = ok_jobs_new(1, 2);
    int ok = 1;
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) ok &= (fds[i] = ok_jobs_subscribe(m)) >= 0;
    CHECK("max subscribers", ok);
    CHECK("over max -> EAGAIN", ok_jobs_subscribe(m) == -1 && errno == EAGAIN);
    CHECK("publish to all", ok_jobs_publish(m, "x", "1") == OK_JOBS_MAX_SUBSCRIBERS);
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) close(fds[i]);
    /* Readers gone: writing must not kill us with SIGPIPE (default action). */
    signal(SIGPIPE, SIG_DFL);
    CHECK("closed readers dropped", ok_jobs_publish(m, "x", "2") == 0);
    sigset_t pend;
    sigemptyset(&pend);
    sigpending(&pend);
    CHECK("no SIGPIPE left pending", sigismember(&pend, SIGPIPE) == 0);
    ok = 1;
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) ok &= (fds[i] = ok_jobs_subscribe(m)) >= 0;
    CHECK("slots reusable", ok);
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) close(fds[i]);
    msleep(3 * OK_JOBS_HEARTBEAT_MS); /* heartbeat alone disposes dead readers */
    pthread_mutex_lock(&m->smu);
    int live = 0;
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) live += m->subs[i] >= 0;
    pthread_mutex_unlock(&m->smu);
    CHECK("heartbeat disposes closed readers", live == 0);

    atomic_store(&g_pipe_fail, 1);
    CHECK("pipe failure", ok_jobs_subscribe(m) == -1 && errno == EMFILE);
    atomic_store(&g_pipe_fail, 0);
    int fd = ok_jobs_subscribe(m);
    CHECK("subscribe after pipe failure", fd >= 0);

    /* Slow consumer: never read until the pipe fills, then drop. */
    char data[3000];
    memset(data, 'y', sizeof data - 1);
    data[sizeof data - 1] = '\0';
    int sent = 0, r;
    while ((r = ok_jobs_publish(m, "big", data)) == 1 && sent < 10000) sent++;
    CHECK("slow consumer dropped", r == 0 && sent > 0);
    static char buf[1 << 20];
    int eof;
    read_until(fd, buf, sizeof buf, 0, NULL, &eof);
    long long last = 0;
    int frames = frames_ok(buf, &last);
    CHECK("slow consumer sees whole frames then EOF", eof && frames == sent + 1);
    close(fd);
    ok_jobs_free(m);
}

/* A disconnected reader's slot is reclaimed by subscribe itself, without
 * waiting for a write or heartbeat to notice (heartbeat parked here). */
static void test_subscriber_reclaim(void)
{
    int fds[OK_JOBS_MAX_SUBSCRIBERS], ok = 1;
    g_hb_ms = 600000;
    ok_jobs *m = ok_jobs_new(1, 2);
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) ok &= (fds[i] = ok_jobs_subscribe(m)) >= 0;
    CHECK("reclaim: full", ok && ok_jobs_subscribe(m) == -1 && errno == EAGAIN);
    for (int i = 0; i < 3; i++) close(fds[i]);
    for (int i = 0; i < 3; i++) ok &= (fds[i] = ok_jobs_subscribe(m)) >= 0;
    CHECK("reclaim: closed readers' slots reused without a write", ok);
    errno = 0;
    CHECK("reclaim: live readers keep their slots", ok_jobs_subscribe(m) == -1 && errno == EAGAIN);
    CHECK("reclaim: all live readers reached", ok_jobs_publish(m, "x", "1") == OK_JOBS_MAX_SUBSCRIBERS);
    for (int i = 0; i < OK_JOBS_MAX_SUBSCRIBERS; i++) close(fds[i]);
    ok_jobs_free(m);
    g_hb_ms = 50;
}

/* ---- throttled progress / cancelling ------------------------------------- */

static int count_str(const char *s, const char *needle)
{
    int n = 0;
    for (const char *p = s; (p = strstr(p, needle)); p++) n++;
    return n;
}

static int job_burst(ok_job *j, void *arg)
{
    char msg[32];
    (void)arg;
    ok_job_progress(j, 1, 100, "a"); /* within the gap of the "running" event */
    ok_job_progress(j, 2, 100, "b");
    ok_job_progress(j, 3, 100, "c"); /* trailing: must still arrive */
    msleep(4 * g_progress_ms);
    for (unsigned i = 0; i < 40; i++) { /* ~400 ms of updates every 10 ms */
        snprintf(msg, sizeof msg, "s%u", i);
        ok_job_progress(j, 10 + i, 100, msg);
        msleep(10);
    }
    ok_job_progress(j, 99, 100, "last"); /* then quiet until the gate opens */
    return job_gate(j, arg);
}

static void test_progress_flush(void)
{
    static char buf[65536];
    int eof;
    g_progress_ms = 100;
    g_hb_ms = 600000; /* the flush must not depend on heartbeat wakeups */
    gate_set(0);
    ok_jobs *m = ok_jobs_new(1, 2);
    int fd = ok_jobs_subscribe(m);
    long long t0 = now_ms();
    long long id = ok_jobs_submit(m, "burst", job_burst, NULL, NULL);
    size_t n = read_until(fd, buf, sizeof buf, 0, "\"message\":\"c\"", &eof);
    long long dt = now_ms() - t0;
    CHECK("trailing progress delivered while job is quiet",
          strstr(buf, "\"done\":3,\"total\":100,\"message\":\"c\"") != NULL);
    CHECK("trailing progress waited for the gap", dt >= g_progress_ms - 1);
    CHECK("intermediate throttled updates coalesced",
          !strstr(buf, "\"message\":\"a\"") && !strstr(buf, "\"message\":\"b\""));
    n = read_until(fd, buf, sizeof buf, n, "\"message\":\"last\"", &eof);
    CHECK("final trailing update delivered (job still running)",
          strstr(buf, "\"done\":99,\"total\":100,\"message\":\"last\"") && state_is(m, id, "running"));
    msleep(3 * g_progress_ms);
    n = read_until(fd, buf, sizeof buf, n, NULL, &eof);
    int prog = count_str(buf, "\"state\":\"running\"");
    /* running + "c" + (~400 ms of updates / 100 ms gap, +2 slack) + "last" */
    CHECK("progress still bounded by the gap", prog >= 4 && prog <= 1 + 1 + 6 + 1);
    CHECK("no duplicate after flush", count_str(buf, "\"message\":\"last\"") == 1);
    long long last = 0;
    CHECK("flushed frames whole and ordered", frames_ok(buf, &last) == prog + 2); /* + ready + queued */
    gate_set(1);
    CHECK("burst done", wait_state(m, id, "done"));
    close(fd);
    ok_jobs_free(m);
    g_progress_ms = 0;
    g_hb_ms = 50;
}

static void test_cancelling(void)
{
    static char buf[65536];
    char js[1024];
    int eof;
    g_progress_ms = 600000; /* a throttled path would never deliver */
    gate_set(0);
    ok_jobs *m = ok_jobs_new(1, 2);
    int fd = ok_jobs_subscribe(m);
    long long id = ok_jobs_submit(m, "slow", job_gate, NULL, NULL);
    size_t n = read_until(fd, buf, sizeof buf, 0, "\"state\":\"running\"", &eof);
    ok_jobs_json(m, id, js, sizeof js);
    CHECK("running not cancelling", strstr(buf, "\"state\":\"running\"") && strstr(js, "\"cancelling\":false}"));
    CHECK("cancel running", ok_jobs_cancel(m, id) == 0);
    n = read_until(fd, buf, sizeof buf, n, "\"cancelling\":true", &eof);
    CHECK("cancelling event emitted immediately",
          strstr(buf, "\"state\":\"running\",\"done\":0,\"total\":0,\"message\":\"\",\"cancelling\":true}") != NULL);
    ok_jobs_json(m, id, js, sizeof js);
    CHECK("json shows cancelling", strstr(js, "\"state\":\"running\"") && strstr(js, "\"cancelling\":true}"));
    CHECK("second cancel is a no-op", ok_jobs_cancel(m, id) == 0);
    gate_set(1);
    CHECK("cancel-ignoring job done", wait_state(m, id, "done"));
    n = read_until(fd, buf, sizeof buf, n, "\"state\":\"done\"", &eof);
    CHECK("final state clears cancelling, cancelling sent once",
          strstr(buf, "\"state\":\"done\",\"done\":0,\"total\":0,\"message\":\"\",\"cancelling\":false}") &&
              count_str(buf, "\"cancelling\":true") == 1);
    close(fd);
    ok_jobs_free(m);
    g_progress_ms = 0;
}

/* ---- concurrency stress ---------------------------------------------------- */

static ok_jobs *g_sm;
static atomic_int g_stop_aux, g_submitted, g_sub_ok;

static int job_stress(ok_job *j, void *arg)
{
    unsigned n = (unsigned)(size_t)arg % 5;
    for (unsigned i = 0; i < n && !ok_job_cancelled(j); i++) {
        ok_job_progress(j, i, n, "step");
        msleep(0);
    }
    return (int)(ok_job_id(j) % 7 == 0);
}

static void *submitter(void *p)
{
    (void)p;
    for (int i = 0; i < 300; i++) {
        long long id;
        while ((id = ok_jobs_submit(g_sm, "stress", job_stress, (void *)(size_t)i, count_destroy)) < 0 && errno == EAGAIN)
            msleep(1);
        if (id > 0) atomic_fetch_add(&g_submitted, 1);
    }
    return NULL;
}

static void *aux(void *p)
{
    static char buf[1 << 16];
    unsigned seed = 1;
    while (!atomic_load(&g_stop_aux)) {
        if (p) { /* canceller */
            seed = seed * 1103515245u + 12345u;
            ok_jobs_cancel(g_sm, (long long)(seed % 1200) + 1);
        } else {
            ok_jobs_json(g_sm, 0, buf, sizeof buf);
            ok_jobs_publish(g_sm, "tick", "{}");
        }
        msleep(0);
    }
    return NULL;
}

static void *reader(void *p)
{
    int fd = *(int *)p;
    char chunk[4096], frame[8192];
    size_t have = 0;
    long long last = 0;
    int bad = 0;
    ssize_t r;
    while ((r = read(fd, chunk, sizeof chunk)) > 0) {
        for (ssize_t i = 0; i < r; i++) {
            if (have < sizeof frame - 1) frame[have++] = chunk[i];
            if (have >= 2 && frame[have - 1] == '\n' && frame[have - 2] == '\n') {
                frame[have] = '\0';
                long long id;
                if (frame[0] != ':' && (sscanf(frame, "id: %lld", &id) != 1 || id <= last)) bad = 1;
                else if (frame[0] != ':') last = id;
                have = 0;
            }
        }
    }
    atomic_store(&g_sub_ok, !bad && have == 0 && last > 0);
    close(fd);
    return NULL;
}

static void test_stress(void)
{
    pthread_t sub[4], ax[2], rd;
    atomic_store(&g_destroyed, 0);
    atomic_store(&g_submitted, 0);
    g_sm = ok_jobs_new(4, 32);
    int fd = ok_jobs_subscribe(g_sm);
    pthread_create(&rd, NULL, reader, &fd);
    pthread_create(&ax[0], NULL, aux, NULL);
    pthread_create(&ax[1], NULL, aux, (void *)1);
    for (int i = 0; i < 4; i++) pthread_create(&sub[i], NULL, submitter, NULL);
    for (int i = 0; i < 4; i++) pthread_join(sub[i], NULL);
    for (int i = 0; i < 5000 && unfinished(g_sm); i++) msleep(1);
    CHECK("stress: all finished", unfinished(g_sm) == 0);
    atomic_store(&g_stop_aux, 1);
    pthread_join(ax[0], NULL);
    pthread_join(ax[1], NULL);
    CHECK("stress: destroy == submitted", atomic_load(&g_destroyed) == atomic_load(&g_submitted) &&
                                              atomic_load(&g_submitted) == 1200);
    ok_jobs_free(g_sm);
    pthread_join(rd, NULL);
    CHECK("stress: reader saw ordered whole frames (or was dropped cleanly)", atomic_load(&g_sub_ok));
}

/* ---- rollback -------------------------------------------------------------- */

static void test_rollback(void)
{
    for (int at = 1; at <= 2; at++) {
        atomic_store(&g_alloc_calls, 0);
        atomic_store(&g_alloc_fail_at, at);
        errno = 0;
        ok_jobs *m = ok_jobs_new(2, 2);
        atomic_store(&g_alloc_fail_at, 0);
        CHECK("new alloc failure rolls back", m == NULL && errno == ENOMEM);
    }
    for (int at = 1; at <= 3; at++) { /* 2 workers + heartbeat */
        atomic_store(&g_thr_calls, 0);
        atomic_store(&g_thr_fail_at, at);
        errno = 0;
        ok_jobs *m = ok_jobs_new(2, 2);
        atomic_store(&g_thr_fail_at, 0);
        CHECK("new thread failure rolls back", m == NULL && errno == EAGAIN);
    }
    ok_jobs *m = ok_jobs_new(1, 2);
    atomic_store(&g_alloc_calls, 0);
    atomic_store(&g_alloc_fail_at, 1);
    errno = 0;
    CHECK("submit ENOMEM", ok_jobs_submit(m, "x", job_ok, NULL, count_destroy) == -1 && errno == ENOMEM);
    atomic_store(&g_alloc_fail_at, 0);
    long long id = ok_jobs_submit(m, "x", job_ok, NULL, NULL);
    CHECK("submit after ENOMEM", id == 1 && wait_state(m, id, "done"));
    ok_jobs_free(m);
}

int main(void)
{
    test_args();
    test_lifecycle();
    test_message();
    test_capacity_and_cancel();
    test_history();
    test_stop();
    test_submit_during_stop();
    test_events();
    test_subscriber_limits();
    test_subscriber_reclaim();
    test_progress_flush();
    test_cancelling();
    test_stress();
    test_rollback();
    printf("1..%d\n", g_run);
    return g_fail ? 1 : 0;
}
