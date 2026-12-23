/*
 * okcore_platform.c: First-party reusable Linux OkCore platform C adapter
 * for OkLang v0.7 applications.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* pthread_cond_timedwait_relative_np on Darwin */
#endif

#include "okcore_platform.h"
#include "okcore_gen.h"
#include "ok_platform.h"

#include <ok/jobs.h>
#include <ok/ok.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- Scope and lifetime validation -------------------------------------- */

#define OKCORE_DOMAIN_TAG UINT64_C(0x4F4B434F52453037) /* "OKCORE07" */

typedef enum okcore_scope_kind {
    OKCORE_SCOPE_APP = 1,
    OKCORE_SCOPE_REQ = 2,
    OKCORE_SCOPE_JOB = 3
} okcore_scope_kind;

/*
 * First member of every context below. The bridge comes first, so the
 * ok_host_okcore_* and ok_host_plat_* adapters read the same type at the same
 * address and each checks it: okcore by OKCORE_DOMAIN_TAG and kind, platform by
 * the bound `plat`, which is this callback's own and dies with it.
 */
typedef struct okcore_scope_head {
    ok_plat_bridge bridge;
    ok_plat_host plat;       /* unused (all zero) without a data root */
    okcore_scope_kind kind;
    uint32_t depth;
    bool active;
} okcore_scope_head;

typedef enum okcore_runtime_state {
    OKCORE_RT_INIT = 0,
    OKCORE_RT_SERVING = 1,
    OKCORE_RT_DRAINED = 2,
    OKCORE_RT_STOPPED = 3
} okcore_runtime_state;

typedef struct okcore_route_entry {
    int method;
    int64_t tag;
    char path[OKCORE_MAX_PATH];
} okcore_route_entry;

typedef struct okcore_job_kind_entry {
    int64_t tag;
    char kind[OK_JOBS_MAX_KIND + 1];
} okcore_job_kind_entry;

typedef struct okcore_runtime {
    okcore_platform_config cfg;
    int data_fd; /* cfg.data_root, or -1; only borrowed by the callbacks' hosts */

    pthread_mutex_t mu;
    okcore_runtime_state state;
    bool shutdown_requested;
    bool jobs_initialized;

    ok_app *app;
    unsigned bound_port;
    ok_jobs *jobs;

    okcore_route_entry routes[OKCORE_MAX_ROUTES];
    size_t route_count;
    ok_route ok_routes[OKCORE_MAX_ROUTES];
    size_t ok_route_count;
    bool has_write_routes;

    okcore_job_kind_entry job_kinds[OKCORE_MAX_JOB_KINDS];
    size_t job_kind_count;

    _Atomic int64_t request_count;
    int64_t submitted_count;
    int64_t running_count;
    int64_t done_count;
    int64_t failed_count;
    int64_t cancelled_count;

    pthread_mutex_t wait_mu;
    pthread_cond_t wait_cv;
} okcore_runtime;

/* Stack-scoped contexts passed across OkLang as `&ctx.head.bridge`. */
typedef struct okcore_app_ctx {
    okcore_scope_head head;
    okcore_runtime *rt;
} okcore_app_ctx;

typedef struct okcore_req_ctx {
    okcore_scope_head head;
    okcore_runtime *rt;
    const ok_request *req;
    ok_response *res;
    bool response_sent;

    bool json_active;
    int json_status;
    size_t json_count;
    ok_json_field json_fields[OKCORE_MAX_JSON_FIELDS];
    char json_keys[OKCORE_MAX_JSON_FIELDS][OKCORE_MAX_JSON_KEY];
    char json_strs[OKCORE_MAX_JSON_FIELDS][OKCORE_MAX_JSON_STR];
} okcore_req_ctx;

typedef struct okcore_job_ctx {
    okcore_scope_head head;
    okcore_runtime *rt;
    ok_job *job;
} okcore_job_ctx;

typedef struct okcore_job_payload {
    okcore_runtime *rt;
    int64_t job_tag;
    int64_t arg1;
    int64_t arg2;
    bool ran;
} okcore_job_payload;

static bool poll_job_cancelled(void *user)
{
    return ok_job_cancelled((ok_job *)user) != 0;
}

/* Starts a callback's scope. Its platform host has its own handles and quotas,
 * so callbacks on different threads share nothing but the root directory fd. */
static bool scope_begin(okcore_scope_head *h, okcore_scope_kind kind,
                        const okcore_runtime *rt, ok_job *job)
{
    ok_plat_host *plat = NULL;
    if (rt->data_fd >= 0) {
        ok_plat_config pc = ok_plat_config_default();
        pc.root_fd = rt->data_fd;
        if (job) {
            /* A cancelled job gets OK_PLAT_ERR_CANCELLED, also if it never polls. */
            pc.cancel_mode = OK_PLAT_CANCEL_ERROR;
            pc.cancel_poll = poll_job_cancelled;
            pc.cancel_user = job;
        }
        if (ok_plat_host_init(&h->plat, &pc) != OK_PLAT_OK) return false;
        plat = &h->plat;
    }
    h->kind = kind;
    h->depth = (kind == OKCORE_SCOPE_APP) ? 0 : 1;
    h->active = true;
    ok_plat_bridge_init(&h->bridge, plat, OKCORE_DOMAIN_TAG, h);
    return true;
}

/* Ends it after a return, an error, a cancel or a trap alike: every buffer and
 * list is freed, every file and directory closed, every token stale. */
static void scope_end(okcore_scope_head *h)
{
    h->active = false;
    ok_plat_bridge_invalidate(&h->bridge);
    ok_plat_host_destroy(&h->plat); /* does nothing if never initialized */
}

/* The live OkCore scope behind ctx, or NULL: any other host fails the tag check. */
static okcore_scope_head *scope_from_ctx(ok_host *ctx)
{
    okcore_scope_head *h = (okcore_scope_head *)ok_plat_domain_from_ctx(ctx, OKCORE_DOMAIN_TAG);
    return (h && h->active && h->depth <= OKCORE_MAX_REENTRY_DEPTH) ? h : NULL;
}

static okcore_app_ctx *as_app_ctx(ok_host *ctx)
{
    okcore_scope_head *h = scope_from_ctx(ctx);
    if (!h || h->kind != OKCORE_SCOPE_APP) return NULL;
    okcore_app_ctx *c = (okcore_app_ctx *)(void *)h;
    return c->rt ? c : NULL;
}

static okcore_req_ctx *as_req_ctx(ok_host *ctx)
{
    okcore_scope_head *h = scope_from_ctx(ctx);
    if (!h || h->kind != OKCORE_SCOPE_REQ) return NULL;
    okcore_req_ctx *c = (okcore_req_ctx *)(void *)h;
    return (c->rt && c->req && c->res) ? c : NULL;
}

static okcore_job_ctx *as_job_ctx(ok_host *ctx)
{
    okcore_scope_head *h = scope_from_ctx(ctx);
    if (!h || h->kind != OKCORE_SCOPE_JOB) return NULL;
    okcore_job_ctx *c = (okcore_job_ctx *)(void *)h;
    return (c->rt && c->job) ? c : NULL;
}

static okcore_runtime *as_app_or_req_rt(ok_host *ctx)
{
    okcore_app_ctx *a = as_app_ctx(ctx);
    if (a) return a->rt;
    okcore_req_ctx *r = as_req_ctx(ctx);
    return r ? r->rt : NULL;
}

/* ---- Helpers ------------------------------------------------------------ */

static int method_from_str(const char *m)
{
    if (!m) return 0;
    if (strcmp(m, "GET") == 0) return OKCORE_METHOD_GET;
    if (strcmp(m, "HEAD") == 0) return OKCORE_METHOD_HEAD;
    if (strcmp(m, "POST") == 0) return OKCORE_METHOD_POST;
    if (strcmp(m, "PUT") == 0) return OKCORE_METHOD_PUT;
    if (strcmp(m, "DELETE") == 0) return OKCORE_METHOD_DELETE;
    if (strcmp(m, "PATCH") == 0) return OKCORE_METHOD_PATCH;
    return 0;
}

static bool valid_register_method(int64_t m)
{
    return m == OKCORE_METHOD_GET ||
           m == OKCORE_METHOD_POST ||
           m == OKCORE_METHOD_PUT ||
           m == OKCORE_METHOD_DELETE ||
           m == OKCORE_METHOD_PATCH;
}

static bool valid_http_status_body(int64_t status)
{
    if (status < 200 || status > 599) return false;
    if (status == 204 || status == 205 || status == 304) return false;
    return true;
}

static bool valid_http_status_empty(int64_t status)
{
    if (status == 204) return true;
    return valid_http_status_body(status);
}

static bool valid_route_path(const char *path)
{
    if (!path || path[0] != '/') return false;
    size_t len = strlen(path);
    if (len == 0 || len >= OKCORE_MAX_PATH) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c < 0x21 || c > 0x7E) return false;
        if (c == '?' || c == '#' || c == '\\') return false;
        if (c == '/' && i + 1 < len && path[i + 1] == '/') return false;
    }
    /* Reject "." or ".." path segments. */
    const char *p = path + 1;
    while (*p != '\0') {
        const char *slash = strchr(p, '/');
        size_t seg_len = slash ? (size_t)(slash - p) : strlen(p);
        if ((seg_len == 1 && p[0] == '.') ||
            (seg_len == 2 && p[0] == '.' && p[1] == '.')) {
            return false;
        }
        if (!slash) break;
        p = slash + 1;
    }
    return true;
}

static bool valid_job_kind(const char *kind)
{
    if (!kind) return false;
    size_t len = strlen(kind);
    if (len == 0 || len > OK_JOBS_MAX_KIND) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)kind[i];
        bool ok = (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == ':' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static bool parse_strict_i64(const char *s, int64_t *out)
{
    if (!s || s[0] == '\0') return false;
    const char *p = s;
    if (*p == '-') p++;
    if (*p < '0' || *p > '9') return false;
    for (const char *q = p; *q != '\0'; q++) {
        if (*q < '0' || *q > '9') return false;
    }
    errno = 0;
    char *end = NULL;
    long long v = strtoll(s, &end, 10);
    if (errno != 0 || !end || *end != '\0') return false;
    if (v < INT64_MIN || v > INT64_MAX) return false;
    *out = (int64_t)v;
    return true;
}

static void wakeup_waiters(okcore_runtime *rt)
{
    pthread_mutex_lock(&rt->wait_mu);
    pthread_cond_broadcast(&rt->wait_cv);
    pthread_mutex_unlock(&rt->wait_mu);
}

static const okcore_route_entry *find_route(const okcore_runtime *rt, int method, const char *path)
{
    int match_method = (method == OKCORE_METHOD_HEAD) ? OKCORE_METHOD_GET : method;
    for (size_t i = 0; i < rt->route_count; i++) {
        if (rt->routes[i].method == match_method &&
            strcmp(rt->routes[i].path, path) == 0) {
            return &rt->routes[i];
        }
    }
    return NULL;
}

static bool build_allow_header(const okcore_runtime *rt, const char *path,
                               char *out, size_t cap)
{
    bool has_get = false, has_post = false, has_put = false;
    bool has_delete = false, has_patch = false;
    for (size_t i = 0; i < rt->route_count; i++) {
        if (strcmp(rt->routes[i].path, path) != 0) continue;
        switch (rt->routes[i].method) {
        case OKCORE_METHOD_GET:    has_get = true; break;
        case OKCORE_METHOD_POST:   has_post = true; break;
        case OKCORE_METHOD_PUT:    has_put = true; break;
        case OKCORE_METHOD_DELETE: has_delete = true; break;
        case OKCORE_METHOD_PATCH:  has_patch = true; break;
        default: break;
        }
    }
    out[0] = '\0';
    const char *names[6];
    size_t n = 0;
    if (has_get)    { names[n++] = "GET"; names[n++] = "HEAD"; }
    if (has_post)   names[n++] = "POST";
    if (has_put)    names[n++] = "PUT";
    if (has_delete) names[n++] = "DELETE";
    if (has_patch)  names[n++] = "PATCH";
    if (n == 0) return false;

    size_t pos = 0;
    for (size_t i = 0; i < n; i++) {
        int written = snprintf(out + pos, cap - pos, "%s%s", i ? ", " : "", names[i]);
        if (written < 0 || (size_t)written >= cap - pos) return false;
        pos += (size_t)written;
    }
    return true;
}

static int write_port_file_atomic(const char *path, unsigned port)
{
    if (!path || path[0] == '\0') return 0;
    char tmp[1024];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof tmp) return -1;
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return -1;
    int ok = (fprintf(fp, "%u\n", port) > 0 && fflush(fp) == 0);
    if (fclose(fp) != 0) ok = 0;
    if (!ok) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* Parse OkCore's single-object ok_jobs_json output safely. */
static bool parse_ok_job_json(const char *json, ok_rec_OkJobStatus *out)
{
    memset(out, 0, sizeof *out);
    if (!json) return false;
    const char *p = json;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '{') return false;
    p++;

    bool got_state = false;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p == '}') {
            out->f_found = got_state;
            return got_state;
        }
        if (*p != '"') return false;
        p++;

        char key[32];
        size_t klen = 0;
        while (*p != '\0' && *p != '"') {
            if (*p == '\\' && p[1] != '\0') p++;
            if (klen + 1 < sizeof key) key[klen++] = *p;
            p++;
        }
        if (*p != '"') return false;
        key[klen] = '\0';
        p++;

        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p != ':') return false;
        p++;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;

        if (*p == '"') {
            p++;
            char val[32];
            size_t vlen = 0;
            while (*p != '\0' && *p != '"') {
                if (*p == '\\' && p[1] != '\0') p++;
                if (vlen + 1 < sizeof val) val[vlen++] = *p;
                p++;
            }
            if (*p != '"') return false;
            val[vlen] = '\0';
            p++;

            if (strcmp(key, "state") == 0) {
                got_state = true;
                if (strcmp(val, "queued") == 0) out->f_state = OKCORE_JOB_QUEUED;
                else if (strcmp(val, "running") == 0) out->f_state = OKCORE_JOB_RUNNING;
                else if (strcmp(val, "done") == 0) out->f_state = OKCORE_JOB_DONE;
                else if (strcmp(val, "failed") == 0) out->f_state = OKCORE_JOB_FAILED;
                else if (strcmp(val, "cancelled") == 0) out->f_state = OKCORE_JOB_CANCELLED;
                else out->f_state = OKCORE_JOB_UNKNOWN;
            }
        } else if (*p == '-' || (*p >= '0' && *p <= '9')) {
            char *end = NULL;
            errno = 0;
            long long num = strtoll(p, &end, 10);
            if (errno != 0 || end == p) return false;
            p = end;
            if (strcmp(key, "done") == 0) out->f_done = (int64_t)num;
            else if (strcmp(key, "total") == 0) out->f_total = (int64_t)num;
        } else if (strncmp(p, "true", 4) == 0) {
            p += 4;
            if (strcmp(key, "cancelling") == 0) out->f_cancelling = true;
        } else if (strncmp(p, "false", 5) == 0) {
            p += 5;
            if (strcmp(key, "cancelling") == 0) out->f_cancelling = false;
        } else if (strncmp(p, "null", 4) == 0) {
            p += 4;
        } else {
            return false;
        }

        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') {
            out->f_found = got_state;
            return got_state;
        }
        return false;
    }
    return false;
}

/* ---- OkCore C callbacks -> fixed OkLang callbacks ----------------------- */

static int dispatch_route_to_oklang(okcore_runtime *rt,
                                    const ok_request *req,
                                    ok_response *res,
                                    int method,
                                    int64_t route_tag)
{
    okcore_req_ctx rctx;
    memset(&rctx, 0, sizeof rctx);
    if (!scope_begin(&rctx.head, OKCORE_SCOPE_REQ, rt, NULL)) {
        return ok_res_error(res, 500, "internal error");
    }
    rctx.rt = rt;
    rctx.req = req;
    rctx.res = res;

    atomic_fetch_add(&rt->request_count, 1);

    int64_t ok_rc = 0;
    int trap = ok_fn_okcore_on_route(ok_plat_bridge_as_host(&rctx.head.bridge),
                                     route_tag,
                                     (int64_t)method,
                                     &ok_rc);

    /* Invalidate borrowed scope before returning. */
    scope_end(&rctx.head);
    rctx.req = NULL;
    rctx.res = NULL;

    if (trap != 0) {
        if (!rctx.response_sent) {
            (void)ok_res_error(res, 500, "internal error");
        }
        return 0;
    }
    if (!rctx.response_sent) {
        if (ok_rc >= 400 && ok_rc <= 599) {
            (void)ok_res_error(res, (int)ok_rc, "request failed");
        } else {
            (void)ok_res_error(res, 500, "handler did not produce a response");
        }
    }
    return 0;
}

static int okcore_c_get_handler(const ok_request *req, ok_response *res, void *user)
{
    okcore_runtime *rt = (okcore_runtime *)user;
    const char *path = ok_req_path(req);
    int method = method_from_str(ok_req_method(req));
    const okcore_route_entry *e = find_route(rt, method, path);
    if (!e) {
        return ok_res_error(res, 404, "not found");
    }
    return dispatch_route_to_oklang(rt, req, res, method, e->tag);
}

static int okcore_c_fallback_handler(const ok_request *req, ok_response *res, void *user)
{
    okcore_runtime *rt = (okcore_runtime *)user;
    const char *path = ok_req_path(req);
    char allow[128];
    if (build_allow_header(rt, path, allow, sizeof allow)) {
        if (ok_res_error(res, 405, "method not allowed") == 0) {
            (void)ok_res_header(res, "Allow", allow);
        }
        return 0;
    }
    return ok_res_error(res, 404, "not found");
}

static int okcore_c_write_handler(const ok_request *req, ok_response *res, void *user)
{
    okcore_runtime *rt = (okcore_runtime *)user;
    const char *path = ok_req_path(req);
    int method = method_from_str(ok_req_method(req));
    const okcore_route_entry *e = (method != 0) ? find_route(rt, method, path) : NULL;
    if (e) {
        return dispatch_route_to_oklang(rt, req, res, method, e->tag);
    }
    char allow[128];
    if (build_allow_header(rt, path, allow, sizeof allow)) {
        if (ok_res_error(res, 405, "method not allowed") == 0) {
            (void)ok_res_header(res, "Allow", allow);
        }
        return 0;
    }
    return ok_res_error(res, 404, "not found");
}

static int okcore_c_job_trampoline(ok_job *job, void *arg)
{
    okcore_job_payload *p = (okcore_job_payload *)arg;
    okcore_runtime *rt = p->rt;

    pthread_mutex_lock(&rt->mu);
    p->ran = true;
    rt->running_count++;
    pthread_mutex_unlock(&rt->mu);

    okcore_job_ctx jctx;
    memset(&jctx, 0, sizeof jctx);
    jctx.rt = rt;
    jctx.job = job;

    int64_t ok_rc = 0;
    int trap = -1;
    if (scope_begin(&jctx.head, OKCORE_SCOPE_JOB, rt, job)) {
        trap = ok_fn_okcore_on_job(ok_plat_bridge_as_host(&jctx.head.bridge),
                                   p->job_tag,
                                   (int64_t)ok_job_id(job),
                                   p->arg1,
                                   p->arg2,
                                   &ok_rc);
    }

    /* Invalidate borrowed scope before returning. */
    scope_end(&jctx.head);
    jctx.job = NULL;

    int final_rc = (trap == 0 && ok_rc == 0) ? 0 : -1;
    bool was_cancelled = (final_rc != 0 && ok_job_cancelled(job) != 0);

    pthread_mutex_lock(&rt->mu);
    if (rt->running_count > 0) rt->running_count--;
    if (final_rc == 0) {
        rt->done_count++;
    } else if (was_cancelled) {
        rt->cancelled_count++;
    } else {
        rt->failed_count++;
    }
    pthread_mutex_unlock(&rt->mu);

    return final_rc;
}

static void okcore_c_job_destroy(void *arg)
{
    okcore_job_payload *p = (okcore_job_payload *)arg;
    if (!p) return;
    okcore_runtime *rt = p->rt;
    if (rt) {
        pthread_mutex_lock(&rt->mu);
        if (!p->ran) {
            rt->cancelled_count++;
        }
        pthread_mutex_unlock(&rt->mu);
    }
    free(p);
}

/* ---- Runtime lifecycle cleanup ------------------------------------------ */

static void runtime_cleanup(okcore_runtime *rt)
{
    ok_app *app_to_free = NULL;
    ok_jobs *jobs_to_free = NULL;

    pthread_mutex_lock(&rt->mu);
    rt->shutdown_requested = true;
    if (rt->app && rt->state != OKCORE_RT_SERVING) {
        app_to_free = rt->app;
        rt->app = NULL;
    }
    jobs_to_free = rt->jobs;
    rt->jobs = NULL;
    rt->state = OKCORE_RT_STOPPED;
    pthread_mutex_unlock(&rt->mu);

    wakeup_waiters(rt);
    if (app_to_free) {
        ok_app_free(app_to_free);
    }
    if (jobs_to_free) {
        /* Cancels queued jobs, flags running jobs, joins worker threads. */
        ok_jobs_free(jobs_to_free);
    }
}

/* ---- Host functions: App lifecycle and registration (APP scope) --------- */

int ok_host_okcore_jobs_init(ok_host *ctx, int64_t workers, int64_t capacity,
                             int64_t *ok_out)
{
    okcore_app_ctx *actx = as_app_ctx(ctx);
    if (!actx || !ok_out) return 1;
    okcore_runtime *rt = actx->rt;

    if (workers < 1 || workers > OK_JOBS_MAX_WORKERS ||
        capacity < 1 || capacity > OK_JOBS_MAX_CAPACITY) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }

    pthread_mutex_lock(&rt->mu);
    if (rt->state != OKCORE_RT_INIT || rt->jobs != NULL) {
        pthread_mutex_unlock(&rt->mu);
        *ok_out = OKCORE_ERR_STATE;
        return 0;
    }
    ok_jobs *jobs = ok_jobs_new((unsigned)workers, (unsigned)capacity);
    if (!jobs) {
        pthread_mutex_unlock(&rt->mu);
        *ok_out = OKCORE_ERR_IO;
        return 0;
    }
    rt->jobs = jobs;
    rt->jobs_initialized = true;
    pthread_mutex_unlock(&rt->mu);

    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_job_register(ok_host *ctx, int64_t job_tag, const char *kind,
                                int64_t *ok_out)
{
    okcore_app_ctx *actx = as_app_ctx(ctx);
    if (!actx || !ok_out) return 1;
    okcore_runtime *rt = actx->rt;

    if (job_tag <= 0 || !valid_job_kind(kind)) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }

    pthread_mutex_lock(&rt->mu);
    if (rt->state != OKCORE_RT_INIT) {
        pthread_mutex_unlock(&rt->mu);
        *ok_out = OKCORE_ERR_STATE;
        return 0;
    }
    for (size_t i = 0; i < rt->job_kind_count; i++) {
        if (rt->job_kinds[i].tag == job_tag ||
            strcmp(rt->job_kinds[i].kind, kind) == 0) {
            pthread_mutex_unlock(&rt->mu);
            *ok_out = OKCORE_ERR_EXISTS;
            return 0;
        }
    }
    if (rt->job_kind_count >= OKCORE_MAX_JOB_KINDS) {
        pthread_mutex_unlock(&rt->mu);
        *ok_out = OKCORE_ERR_FULL;
        return 0;
    }
    okcore_job_kind_entry *e = &rt->job_kinds[rt->job_kind_count++];
    e->tag = job_tag;
    memcpy(e->kind, kind, strlen(kind) + 1);
    pthread_mutex_unlock(&rt->mu);

    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_route_register(ok_host *ctx, int64_t method, const char *path,
                                  int64_t route_tag, int64_t *ok_out)
{
    okcore_app_ctx *actx = as_app_ctx(ctx);
    if (!actx || !ok_out) return 1;
    okcore_runtime *rt = actx->rt;

    if (!valid_register_method(method) || route_tag <= 0 || !valid_route_path(path)) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }

    pthread_mutex_lock(&rt->mu);
    if (rt->state != OKCORE_RT_INIT) {
        pthread_mutex_unlock(&rt->mu);
        *ok_out = OKCORE_ERR_STATE;
        return 0;
    }
    for (size_t i = 0; i < rt->route_count; i++) {
        if (rt->routes[i].method == (int)method &&
            strcmp(rt->routes[i].path, path) == 0) {
            pthread_mutex_unlock(&rt->mu);
            *ok_out = OKCORE_ERR_EXISTS;
            return 0;
        }
    }
    if (rt->route_count >= OKCORE_MAX_ROUTES) {
        pthread_mutex_unlock(&rt->mu);
        *ok_out = OKCORE_ERR_FULL;
        return 0;
    }
    okcore_route_entry *e = &rt->routes[rt->route_count++];
    e->method = (int)method;
    e->tag = route_tag;
    memcpy(e->path, path, strlen(path) + 1);
    if (method != OKCORE_METHOD_GET) {
        rt->has_write_routes = true;
    }
    pthread_mutex_unlock(&rt->mu);

    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_app_serve(ok_host *ctx, int64_t *ok_out)
{
    okcore_app_ctx *actx = as_app_ctx(ctx);
    if (!actx || !ok_out) return 1;
    okcore_runtime *rt = actx->rt;

    pthread_mutex_lock(&rt->mu);
    /* Prevent re-entry or double serve. */
    if (rt->state == OKCORE_RT_SERVING) {
        pthread_mutex_unlock(&rt->mu);
        return 1; /* trap 8 on re-entry */
    }
    if (rt->state != OKCORE_RT_INIT) {
        pthread_mutex_unlock(&rt->mu);
        *ok_out = OKCORE_ERR_STATE;
        return 0;
    }
    if (rt->route_count == 0) {
        pthread_mutex_unlock(&rt->mu);
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }

    rt->ok_route_count = 0;
    for (size_t i = 0; i < rt->route_count; i++) {
        if (rt->routes[i].method == OKCORE_METHOD_GET) {
            rt->ok_routes[rt->ok_route_count].path = rt->routes[i].path;
            rt->ok_routes[rt->ok_route_count].handler = okcore_c_get_handler;
            rt->ok_route_count++;
        }
    }

    ok_config ocfg;
    memset(&ocfg, 0, sizeof ocfg);
    ocfg.port = rt->cfg.port;
    ocfg.routes = rt->ok_route_count ? rt->ok_routes : NULL;
    ocfg.route_count = rt->ok_route_count;
    ocfg.user = rt;
    ocfg.max_clients = rt->cfg.max_clients;
    ocfg.timeout_ms = rt->cfg.timeout_ms;
    ocfg.workers = rt->cfg.inline_http ? 0u
                 : (rt->cfg.http_workers ? rt->cfg.http_workers : 4u);
    ocfg.fallback = okcore_c_fallback_handler;
    ocfg.write_handler = rt->has_write_routes ? okcore_c_write_handler : NULL;

    ok_app *app = ok_app_open(&ocfg);
    if (!app) {
        pthread_mutex_unlock(&rt->mu);
        *ok_out = OKCORE_ERR_IO;
        return 0;
    }

    if (rt->cfg.install_signals) {
        if (ok_app_stop_on_signals(app) != 0) {
            ok_app_free(app);
            pthread_mutex_unlock(&rt->mu);
            *ok_out = OKCORE_ERR_STATE;
            return 0;
        }
    }

    rt->app = app;
    rt->bound_port = ok_app_port(app);
    rt->state = OKCORE_RT_SERVING;
    bool already_stopping = rt->shutdown_requested;
    unsigned port = rt->bound_port;
    pthread_mutex_unlock(&rt->mu);

    if (already_stopping) {
        ok_app_stop(app);
    }

    if (rt->cfg.port_file && rt->cfg.port_file[0] != '\0') {
        if (write_port_file_atomic(rt->cfg.port_file, port) != 0) {
            ok_app_stop(app);
        }
    }
    if (rt->cfg.print_url) {
        if (printf("http://127.0.0.1:%u/\n", port) < 0 || fflush(stdout) != 0) {
            ok_app_stop(app);
        }
    }
    if (rt->cfg.on_ready) {
        rt->cfg.on_ready(port, rt->cfg.ready_user);
    }

    int run_rc = ok_app_run(app);

    pthread_mutex_lock(&rt->mu);
    rt->app = NULL;
    rt->state = OKCORE_RT_DRAINED;
    pthread_mutex_unlock(&rt->mu);

    ok_app_free(app);

    *ok_out = (run_rc == 0) ? OKCORE_OK : OKCORE_ERR_IO;
    return 0;
}

int ok_host_okcore_app_shutdown(ok_host *ctx, int64_t *ok_out)
{
    okcore_app_ctx *actx = as_app_ctx(ctx);
    if (!actx || !ok_out) return 1;
    okcore_runtime *rt = actx->rt;

    runtime_cleanup(rt);
    *ok_out = OKCORE_OK;
    return 0;
}

/* ---- Host functions: App inspection & shutdown signal (APP or REQ) ------ */

int ok_host_okcore_app_port(ok_host *ctx, int64_t *ok_out)
{
    okcore_runtime *rt = as_app_or_req_rt(ctx);
    if (!rt || !ok_out) return 1;
    pthread_mutex_lock(&rt->mu);
    unsigned port = rt->bound_port;
    pthread_mutex_unlock(&rt->mu);
    *ok_out = (int64_t)port;
    return 0;
}

int ok_host_okcore_app_request_shutdown(ok_host *ctx, int64_t *ok_out)
{
    okcore_runtime *rt = as_app_or_req_rt(ctx);
    if (!rt || !ok_out) return 1;

    pthread_mutex_lock(&rt->mu);
    rt->shutdown_requested = true;
    if (rt->state == OKCORE_RT_SERVING && rt->app != NULL) {
        ok_app_stop(rt->app);
    }
    pthread_mutex_unlock(&rt->mu);

    wakeup_waiters(rt);
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_app_is_stopping(ok_host *ctx, bool *ok_out)
{
    okcore_runtime *rt = as_app_or_req_rt(ctx);
    if (!rt || !ok_out) return 1;
    pthread_mutex_lock(&rt->mu);
    bool stopping = rt->shutdown_requested ||
                    rt->state == OKCORE_RT_DRAINED ||
                    rt->state == OKCORE_RT_STOPPED;
    pthread_mutex_unlock(&rt->mu);
    *ok_out = stopping;
    return 0;
}

int ok_host_okcore_app_request_count(ok_host *ctx, int64_t *ok_out)
{
    okcore_runtime *rt = as_app_or_req_rt(ctx);
    if (!rt || !ok_out) return 1;
    *ok_out = atomic_load(&rt->request_count);
    return 0;
}

/* ---- Host functions: Request inspection (REQ scope) --------------------- */

int ok_host_okcore_req_method_code(ok_host *ctx, int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    *ok_out = (int64_t)method_from_str(ok_req_method(rctx->req));
    return 0;
}

int ok_host_okcore_req_path_eq(ok_host *ctx, const char *expected, bool *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!expected) {
        *ok_out = false;
        return 0;
    }
    *ok_out = (strcmp(ok_req_path(rctx->req), expected) == 0);
    return 0;
}

int ok_host_okcore_req_query_present(ok_host *ctx, const char *key, bool *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!key) {
        *ok_out = false;
        return 0;
    }
    char buf[OKCORE_MAX_JSON_STR];
    int rc = ok_req_param(rctx->req, key, buf, sizeof buf, NULL);
    *ok_out = (rc == OK_PARAM_OK || rc == OK_PARAM_TOO_LONG);
    return 0;
}

int ok_host_okcore_req_query_eq(ok_host *ctx, const char *key,
                                const char *expected, bool *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!key || !expected) {
        *ok_out = false;
        return 0;
    }
    char buf[OKCORE_MAX_JSON_STR];
    int rc = ok_req_param(rctx->req, key, buf, sizeof buf, NULL);
    *ok_out = (rc == OK_PARAM_OK && strcmp(buf, expected) == 0);
    return 0;
}

int ok_host_okcore_req_query_int(ok_host *ctx, const char *key,
                                 ok_rec_OkQueryInt *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    ok_rec_OkQueryInt res = { .f_status = OKCORE_PARAM_INVALID, .f_value = 0 };
    if (!key) {
        *ok_out = res;
        return 0;
    }
    char buf[64];
    int rc = ok_req_param(rctx->req, key, buf, sizeof buf, NULL);
    if (rc == OK_PARAM_MISSING) {
        res.f_status = OKCORE_PARAM_MISSING;
    } else if (rc == OK_PARAM_TOO_LONG) {
        res.f_status = OKCORE_PARAM_TOO_LONG;
    } else if (rc == OK_PARAM_OK) {
        int64_t val = 0;
        if (parse_strict_i64(buf, &val)) {
            res.f_status = OKCORE_PARAM_OK;
            res.f_value = val;
        } else {
            res.f_status = OKCORE_PARAM_INVALID;
        }
    } else {
        res.f_status = OKCORE_PARAM_INVALID;
    }
    *ok_out = res;
    return 0;
}

int ok_host_okcore_req_header_eq(ok_host *ctx, const char *name,
                                 const char *expected, bool *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!name || !expected) {
        *ok_out = false;
        return 0;
    }
    char buf[OKCORE_MAX_JSON_STR];
    int rc = ok_req_header(rctx->req, name, buf, sizeof buf);
    *ok_out = (rc == OK_PARAM_OK && strcmp(buf, expected) == 0);
    return 0;
}

int ok_host_okcore_req_body_size(ok_host *ctx, int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    size_t sz = ok_req_body_size(rctx->req);
    *ok_out = (sz > (size_t)INT64_MAX) ? INT64_MAX : (int64_t)sz;
    return 0;
}

/* ---- Host functions: Response building and sending (REQ scope) ---------- */

int ok_host_okcore_res_begin_json(ok_host *ctx, int64_t status, int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!valid_http_status_body(status)) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    rctx->json_active = true;
    rctx->json_status = (int)status;
    rctx->json_count = 0;
    *ok_out = OKCORE_OK;
    return 0;
}

static int json_alloc_slot(okcore_req_ctx *rctx, const char *key, size_t *out_idx)
{
    if (!rctx->json_active) return OKCORE_ERR_STATE;
    if (!key || key[0] == '\0') return OKCORE_ERR_INVALID;
    size_t klen = strlen(key);
    if (klen >= OKCORE_MAX_JSON_KEY) return OKCORE_ERR_INVALID;
    if (rctx->json_count >= OKCORE_MAX_JSON_FIELDS) return OKCORE_ERR_FULL;
    size_t idx = rctx->json_count;
    memcpy(rctx->json_keys[idx], key, klen + 1);
    *out_idx = idx;
    return OKCORE_OK;
}

int ok_host_okcore_res_json_int(ok_host *ctx, const char *key, int64_t value,
                                int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    size_t idx = 0;
    int err = json_alloc_slot(rctx, key, &idx);
    if (err != OKCORE_OK) {
        *ok_out = err;
        return 0;
    }
    ok_json_field f = OK_JSON_NUM(rctx->json_keys[idx], (long long)value);
    rctx->json_fields[idx] = f;
    rctx->json_count++;
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_res_json_bool(ok_host *ctx, const char *key, bool value,
                                 int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    size_t idx = 0;
    int err = json_alloc_slot(rctx, key, &idx);
    if (err != OKCORE_OK) {
        *ok_out = err;
        return 0;
    }
    ok_json_field f = OK_JSON_BOOLEAN(rctx->json_keys[idx], value ? 1 : 0);
    rctx->json_fields[idx] = f;
    rctx->json_count++;
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_res_json_str(ok_host *ctx, const char *key, const char *value,
                                int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!value) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    size_t vlen = strlen(value);
    if (vlen >= OKCORE_MAX_JSON_STR) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    size_t idx = 0;
    int err = json_alloc_slot(rctx, key, &idx);
    if (err != OKCORE_OK) {
        *ok_out = err;
        return 0;
    }
    memcpy(rctx->json_strs[idx], value, vlen + 1);
    ok_json_field f = OK_JSON_STR(rctx->json_keys[idx], rctx->json_strs[idx]);
    rctx->json_fields[idx] = f;
    rctx->json_count++;
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_res_json_req_param(ok_host *ctx, const char *key,
                                      const char *param_key, const char *fallback,
                                      int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!param_key || !fallback) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    size_t idx = 0;
    int err = json_alloc_slot(rctx, key, &idx);
    if (err != OKCORE_OK) {
        *ok_out = err;
        return 0;
    }
    int rc = ok_req_param(rctx->req, param_key,
                          rctx->json_strs[idx], OKCORE_MAX_JSON_STR, NULL);
    if (rc == OK_PARAM_MISSING) {
        size_t flen = strlen(fallback);
        if (flen >= OKCORE_MAX_JSON_STR) {
            *ok_out = OKCORE_ERR_INVALID;
            return 0;
        }
        memcpy(rctx->json_strs[idx], fallback, flen + 1);
    } else if (rc != OK_PARAM_OK) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    ok_json_field f = OK_JSON_STR(rctx->json_keys[idx], rctx->json_strs[idx]);
    rctx->json_fields[idx] = f;
    rctx->json_count++;
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_res_send_json(ok_host *ctx, int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!rctx->json_active) {
        *ok_out = OKCORE_ERR_STATE;
        return 0;
    }
    int rc = ok_res_json(rctx->res, rctx->json_status,
                         rctx->json_fields, rctx->json_count);
    rctx->json_active = false;
    if (rc != 0) {
        *ok_out = (errno == ENOSPC) ? OKCORE_ERR_FULL : OKCORE_ERR_INVALID;
        return 0;
    }
    rctx->response_sent = true;
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_res_send_text(ok_host *ctx, int64_t status, const char *body,
                                 int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!body || !valid_http_status_body(status)) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    int rc = ok_res_bytes(rctx->res, (int)status, "text/plain; charset=utf-8",
                          body, strlen(body));
    if (rc != 0) {
        *ok_out = (errno == ENOSPC || errno == ENOBUFS || errno == ENOMEM)
                ? OKCORE_ERR_FULL : OKCORE_ERR_INVALID;
        return 0;
    }
    rctx->response_sent = true;
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_res_send_error(ok_host *ctx, int64_t status, const char *message,
                                  int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!message || !valid_http_status_body(status)) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    if (ok_res_error(rctx->res, (int)status, message) != 0) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    rctx->response_sent = true;
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_res_send_empty(ok_host *ctx, int64_t status, int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!valid_http_status_empty(status)) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    if (ok_res_empty(rctx->res, (int)status) != 0) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    rctx->response_sent = true;
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_res_set_header(ok_host *ctx, const char *name, const char *value,
                                  int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (!name || !value) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    if (ok_res_header(rctx->res, name, value) != 0) {
        if (errno == EEXIST) *ok_out = OKCORE_ERR_EXISTS;
        else if (errno == ENOSPC) *ok_out = OKCORE_ERR_FULL;
        else *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_res_send_jobs_json(ok_host *ctx, int64_t job_id, int64_t *ok_out)
{
    okcore_req_ctx *rctx = as_req_ctx(ctx);
    if (!rctx || !ok_out) return 1;
    if (job_id < 0) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    okcore_runtime *rt = rctx->rt;
    pthread_mutex_lock(&rt->mu);
    ok_jobs *jobs = rt->jobs;
    pthread_mutex_unlock(&rt->mu);
    if (!jobs) {
        *ok_out = OKCORE_ERR_STATE;
        return 0;
    }

    char buf[OK_MAX_BODY];
    if (ok_jobs_json(jobs, (long long)job_id, buf, sizeof buf) != 0) {
        if (errno == ENOENT) *ok_out = OKCORE_ERR_NOT_FOUND;
        else if (errno == ENOSPC) *ok_out = OKCORE_ERR_FULL;
        else *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    if (ok_res_bytes(rctx->res, 200, "application/json", buf, strlen(buf)) != 0) {
        *ok_out = OKCORE_ERR_FULL;
        return 0;
    }
    rctx->response_sent = true;
    *ok_out = OKCORE_OK;
    return 0;
}

/* ---- Host functions: Job management (APP or REQ scope) ------------------ */

int ok_host_okcore_job_start(ok_host *ctx, int64_t job_tag, int64_t arg1,
                             int64_t arg2, int64_t *ok_out)
{
    okcore_runtime *rt = as_app_or_req_rt(ctx);
    if (!rt || !ok_out) return 1;

    if (job_tag <= 0) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }

    const char *kind = NULL;
    pthread_mutex_lock(&rt->mu);
    ok_jobs *jobs = rt->jobs;
    bool stopping = rt->shutdown_requested || rt->state == OKCORE_RT_STOPPED;
    for (size_t i = 0; i < rt->job_kind_count; i++) {
        if (rt->job_kinds[i].tag == job_tag) {
            kind = rt->job_kinds[i].kind;
            break;
        }
    }
    pthread_mutex_unlock(&rt->mu);

    if (!jobs) {
        *ok_out = OKCORE_ERR_STATE;
        return 0;
    }
    if (stopping) {
        *ok_out = OKCORE_ERR_STOPPING;
        return 0;
    }
    if (!kind) {
        *ok_out = OKCORE_ERR_NOT_FOUND;
        return 0;
    }

    okcore_job_payload *p = (okcore_job_payload *)calloc(1, sizeof *p);
    if (!p) {
        *ok_out = OKCORE_ERR_FULL;
        return 0;
    }
    p->rt = rt;
    p->job_tag = job_tag;
    p->arg1 = arg1;
    p->arg2 = arg2;

    long long id = ok_jobs_submit(jobs, kind, okcore_c_job_trampoline, p,
                                  okcore_c_job_destroy);
    if (id <= 0) {
        int e = errno;
        free(p);
        if (e == EAGAIN || e == ENOMEM) *ok_out = OKCORE_ERR_FULL;
        else if (e == ECANCELED) *ok_out = OKCORE_ERR_STOPPING;
        else *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }

    pthread_mutex_lock(&rt->mu);
    rt->submitted_count++;
    pthread_mutex_unlock(&rt->mu);

    *ok_out = (int64_t)id;
    return 0;
}

int ok_host_okcore_job_cancel(ok_host *ctx, int64_t job_id, int64_t *ok_out)
{
    okcore_runtime *rt = as_app_or_req_rt(ctx);
    if (!rt || !ok_out) return 1;

    if (job_id <= 0) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }

    pthread_mutex_lock(&rt->mu);
    ok_jobs *jobs = rt->jobs;
    pthread_mutex_unlock(&rt->mu);
    if (!jobs) {
        *ok_out = OKCORE_ERR_STATE;
        return 0;
    }

    if (ok_jobs_cancel(jobs, (long long)job_id) != 0) {
        if (errno == ENOENT) *ok_out = OKCORE_ERR_NOT_FOUND;
        else if (errno == EALREADY) *ok_out = OKCORE_ERR_ALREADY;
        else *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }

    wakeup_waiters(rt);
    *ok_out = OKCORE_OK;
    return 0;
}

int ok_host_okcore_job_status(ok_host *ctx, int64_t job_id,
                              ok_rec_OkJobStatus *ok_out)
{
    okcore_runtime *rt = as_app_or_req_rt(ctx);
    if (!rt || !ok_out) return 1;

    ok_rec_OkJobStatus st;
    memset(&st, 0, sizeof st);
    if (job_id <= 0) {
        *ok_out = st;
        return 0;
    }

    pthread_mutex_lock(&rt->mu);
    ok_jobs *jobs = rt->jobs;
    pthread_mutex_unlock(&rt->mu);
    if (!jobs) {
        *ok_out = st;
        return 0;
    }

    char buf[1024];
    if (ok_jobs_json(jobs, (long long)job_id, buf, sizeof buf) != 0) {
        *ok_out = st;
        return 0;
    }

    (void)parse_ok_job_json(buf, &st);
    *ok_out = st;
    return 0;
}

int ok_host_okcore_jobs_summary(ok_host *ctx, ok_rec_OkJobsSummary *ok_out)
{
    okcore_runtime *rt = as_app_or_req_rt(ctx);
    if (!rt || !ok_out) return 1;

    ok_rec_OkJobsSummary s;
    pthread_mutex_lock(&rt->mu);
    s.f_initialized = rt->jobs_initialized;
    s.f_submitted = rt->submitted_count;
    s.f_running = rt->running_count;
    s.f_done = rt->done_count;
    s.f_failed = rt->failed_count;
    s.f_cancelled = rt->cancelled_count;
    pthread_mutex_unlock(&rt->mu);

    *ok_out = s;
    return 0;
}

/* ---- Host functions: Running job control (JOB scope) -------------------- */

int ok_host_okcore_job_is_cancelled(ok_host *ctx, bool *ok_out)
{
    okcore_job_ctx *jctx = as_job_ctx(ctx);
    if (!jctx || !ok_out) return 1;
    *ok_out = (ok_job_cancelled(jctx->job) != 0);
    return 0;
}

int ok_host_okcore_job_report_progress(ok_host *ctx, int64_t done, int64_t total,
                                       const char *message, int64_t *ok_out)
{
    okcore_job_ctx *jctx = as_job_ctx(ctx);
    if (!jctx || !ok_out) return 1;
    if (done < 0 || total < 0 || done > (int64_t)UINT_MAX || total > (int64_t)UINT_MAX) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    const char *msg = (message && message[0] != '\0') ? message : NULL;
    ok_job_progress(jctx->job, (unsigned)done, (unsigned)total, msg);
    *ok_out = OKCORE_OK;
    return 0;
}

static struct timespec ts_add_ms(struct timespec base, int64_t ms)
{
    base.tv_sec += (time_t)(ms / 1000);
    base.tv_nsec += (long)((ms % 1000) * 1000000L);
    if (base.tv_nsec >= 1000000000L) {
        base.tv_sec += 1;
        base.tv_nsec -= 1000000000L;
    }
    return base;
}

static bool ts_reached(struct timespec now, struct timespec target)
{
    if (now.tv_sec > target.tv_sec) return true;
    if (now.tv_sec == target.tv_sec && now.tv_nsec >= target.tv_nsec) return true;
    return false;
}

int ok_host_okcore_job_wait_ms(ok_host *ctx, int64_t ms, int64_t *ok_out)
{
    okcore_job_ctx *jctx = as_job_ctx(ctx);
    if (!jctx || !ok_out) return 1;
    if (ms < 0 || ms > OKCORE_MAX_WAIT_MS) {
        *ok_out = OKCORE_ERR_INVALID;
        return 0;
    }
    if (ok_job_cancelled(jctx->job) != 0) {
        *ok_out = OKCORE_WAIT_CANCELLED;
        return 0;
    }
    if (ms == 0) {
        *ok_out = OKCORE_WAIT_DONE;
        return 0;
    }

    okcore_runtime *rt = jctx->rt;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    struct timespec deadline = ts_add_ms(start, ms);

    pthread_mutex_lock(&rt->wait_mu);
    for (;;) {
        if (ok_job_cancelled(jctx->job) != 0) {
            pthread_mutex_unlock(&rt->wait_mu);
            *ok_out = OKCORE_WAIT_CANCELLED;
            return 0;
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (ts_reached(now, deadline)) {
            pthread_mutex_unlock(&rt->wait_mu);
            *ok_out = OKCORE_WAIT_DONE;
            return 0;
        }
        /* Cap each timedwait slice at 15ms so ok_jobs_free cancellation wakes promptly. */
#if defined(__APPLE__)
        int64_t rem_ns = (int64_t)(deadline.tv_sec - now.tv_sec) * 1000000000LL
                       + (int64_t)(deadline.tv_nsec - now.tv_nsec);
        if (rem_ns > 15000000LL) rem_ns = 15000000LL;
        if (rem_ns > 0) {
            struct timespec rel = {
                (time_t)(rem_ns / 1000000000LL),
                (long)(rem_ns % 1000000000LL)
            };
            (void)pthread_cond_timedwait_relative_np(&rt->wait_cv, &rt->wait_mu, &rel);
        }
#else
        struct timespec slice = ts_add_ms(now, 15);
        struct timespec wake = ts_reached(slice, deadline) ? deadline : slice;
        (void)pthread_cond_timedwait(&rt->wait_cv, &rt->wait_mu, &wake);
#endif
    }
}

/* ---- Public platform entry point ---------------------------------------- */

void okcore_platform_config_default(okcore_platform_config *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof *cfg);
    cfg->port = 0;
    cfg->http_workers = 4;
    cfg->inline_http = false;
    cfg->max_clients = 0;
    cfg->timeout_ms = 0;
    cfg->install_signals = true;
    cfg->ignore_sigpipe = true;
    cfg->print_url = true;
    cfg->port_file = NULL;
    cfg->on_ready = NULL;
    cfg->ready_user = NULL;
}

int okcore_platform_run(const okcore_platform_config *cfg, int64_t *out_app_exit)
{
    okcore_runtime rt;
    memset(&rt, 0, sizeof rt);
    if (cfg) {
        rt.cfg = *cfg;
    } else {
        okcore_platform_config_default(&rt.cfg);
    }

    rt.data_fd = -1;
    if (rt.cfg.data_root) {
        rt.data_fd = open(rt.cfg.data_root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (rt.data_fd < 0) {
            fprintf(stderr, "okcore: cannot open data root: %s\n", strerror(errno));
            if (out_app_exit) *out_app_exit = -1;
            return 1;
        }
    }

    if (rt.cfg.ignore_sigpipe) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_IGN;
        (void)sigaction(SIGPIPE, &sa, NULL);
    }

    if (pthread_mutex_init(&rt.mu, NULL) != 0) {
        if (rt.data_fd >= 0) close(rt.data_fd);
        if (out_app_exit) *out_app_exit = -1;
        return 1;
    }
    if (pthread_mutex_init(&rt.wait_mu, NULL) != 0) {
        pthread_mutex_destroy(&rt.mu);
        if (rt.data_fd >= 0) close(rt.data_fd);
        if (out_app_exit) *out_app_exit = -1;
        return 1;
    }
#if defined(__APPLE__)
    if (pthread_cond_init(&rt.wait_cv, NULL) != 0) {
        pthread_mutex_destroy(&rt.wait_mu);
        pthread_mutex_destroy(&rt.mu);
        if (rt.data_fd >= 0) close(rt.data_fd);
        if (out_app_exit) *out_app_exit = -1;
        return 1;
    }
#else
    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    if (pthread_cond_init(&rt.wait_cv, &cattr) != 0) {
        pthread_condattr_destroy(&cattr);
        pthread_mutex_destroy(&rt.wait_mu);
        pthread_mutex_destroy(&rt.mu);
        if (rt.data_fd >= 0) close(rt.data_fd);
        if (out_app_exit) *out_app_exit = -1;
        return 1;
    }
    pthread_condattr_destroy(&cattr);
#endif

    atomic_init(&rt.request_count, 0);

    okcore_app_ctx actx;
    memset(&actx, 0, sizeof actx);
    actx.rt = &rt;

    int64_t app_exit = -1;
    int trap = -1;
    if (scope_begin(&actx.head, OKCORE_SCOPE_APP, &rt, NULL)) {
        trap = ok_fn_app_main(ok_plat_bridge_as_host(&actx.head.bridge), &app_exit);
    }

    /* Invalidate APP scope before cleanup and exit. */
    scope_end(&actx.head);
    actx.rt = NULL;

    /* Guaranteed idempotent cleanup even if app_main returned early or trapped. */
    runtime_cleanup(&rt);
    if (rt.data_fd >= 0) close(rt.data_fd); /* after every callback has ended */

    pthread_cond_destroy(&rt.wait_cv);
    pthread_mutex_destroy(&rt.wait_mu);
    pthread_mutex_destroy(&rt.mu);

    if (out_app_exit) {
        *out_app_exit = (trap == 0) ? app_exit : -1;
    }
    return (trap == 0 && app_exit == 0) ? 0 : 1;
}
