/*
 * okcore_platform.h: First-party reusable Linux OkCore platform C adapter
 * for OkLang v0.7 applications.
 *
 * Design guarantees:
 *  - Incomplete `struct ok_host` (never defined in any TU); every host context
 *    is a stack-scoped typed struct that starts with platform/'s
 *    `ok_plat_bridge` and is validated on entry by bridge magic, domain tag,
 *    active flag, scope kind and re-entry depth.
 *  - With `data_root` set, the same Host also serves the `plat_*` functions of
 *    platform/ok_plat.ok, from an `ok_plat_host` that belongs to one callback.
 *  - Statically linked fixed named typed callbacks (`ok_fn_app_main`,
 *    `ok_fn_okcore_on_route`, `ok_fn_okcore_on_job`) dispatched by positive
 *    integer tags only (no dynamic symbol lookup, no function pointers in .ok).
 *  - No raw pointers exposed to .ok and no retained borrows across scopes.
 *  - Ordinary operational errors return negative `OKCORE_ERR_*` Int codes (or
 *    typed records) with adapter status 0; scope/lifetime/re-entry violations
 *    return nonzero adapter status so OkLang propagates trap 8.
 */
#ifndef OKCORE_PLATFORM_H
#define OKCORE_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Incomplete opaque Host type matching OkLang v0.7 generated headers. */
#ifndef OK_HOST_TYPEDEF
#define OK_HOST_TYPEDEF
typedef struct ok_host ok_host;
#endif

/* Fixed limits. */
#define OKCORE_MAX_ROUTES          64
#define OKCORE_MAX_JOB_KINDS       32
#define OKCORE_MAX_PATH            256
#define OKCORE_MAX_JSON_FIELDS     24
#define OKCORE_MAX_JSON_KEY        64
#define OKCORE_MAX_JSON_STR        256
#define OKCORE_MAX_WAIT_MS         60000
#define OKCORE_MAX_REENTRY_DEPTH   1

/* HTTP method codes (must match okcore.ok). */
enum {
    OKCORE_METHOD_GET    = 1,
    OKCORE_METHOD_HEAD   = 2,
    OKCORE_METHOD_POST   = 3,
    OKCORE_METHOD_PUT    = 4,
    OKCORE_METHOD_DELETE = 5,
    OKCORE_METHOD_PATCH  = 6
};

/* Ordinary error codes returned to .ok (must match okcore.ok). */
enum {
    OKCORE_OK            =  0,
    OKCORE_ERR_INVALID   = -1,
    OKCORE_ERR_EXISTS    = -2,
    OKCORE_ERR_NOT_FOUND = -3,
    OKCORE_ERR_FULL      = -4,
    OKCORE_ERR_STATE     = -5,
    OKCORE_ERR_ALREADY   = -6,
    OKCORE_ERR_STOPPING  = -7,
    OKCORE_ERR_IO        = -8
};

/* Query parameter status codes (must match okcore.ok & OK_PARAM_*). */
enum {
    OKCORE_PARAM_OK       =  0,
    OKCORE_PARAM_MISSING  =  1,
    OKCORE_PARAM_INVALID  = -1,
    OKCORE_PARAM_TOO_LONG = -2
};

/* Job state codes (must match okcore.ok). */
enum {
    OKCORE_JOB_UNKNOWN   = 0,
    OKCORE_JOB_QUEUED    = 1,
    OKCORE_JOB_RUNNING   = 2,
    OKCORE_JOB_DONE      = 3,
    OKCORE_JOB_FAILED    = 4,
    OKCORE_JOB_CANCELLED = 5
};

/* Wait status codes for okcore_job_wait_ms (must match okcore.ok). */
enum {
    OKCORE_WAIT_DONE      = 0,
    OKCORE_WAIT_CANCELLED = 1
};

/* Platform host configuration (owned by C main / test harness). */
typedef struct okcore_platform_config {
    unsigned port;           /* 0 = ephemeral loopback 127.0.0.1:0 */
    unsigned http_workers;   /* 0..OK_MAX_WORKERS (default 4 if 0 and !inline_http) */
    bool inline_http;        /* true = force workers = 0 (inline on poll thread) */
    unsigned max_clients;    /* 0 = OkCore default */
    unsigned timeout_ms;     /* 0 = OkCore default */
    bool install_signals;    /* true = install SIGINT/SIGTERM via ok_app_stop_on_signals */
    bool ignore_sigpipe;     /* true = ignore SIGPIPE in this process */
    bool print_url;          /* true = print "http://127.0.0.1:<port>/\n" to stdout on ready */
    const char *data_root;   /* optional directory: enables plat_* in callbacks, confined to it;
                                without it a plat_* call traps (8) */
    const char *port_file;   /* optional path to write bound port number atomically */
    void (*on_ready)(unsigned port, void *user); /* optional ready notification */
    void *ready_user;
} okcore_platform_config;

/* Default config: ephemeral loopback port, 4 HTTP workers, signals + SIGPIPE handled. */
void okcore_platform_config_default(okcore_platform_config *cfg);

/*
 * Run the statically linked OkLang application (`ok_fn_app_main`).
 *
 * Returns 0 if `app_main` completed normally and returned 0.
 * If `out_app_exit` is non-NULL, stores the Int value returned by `app_main`
 * (or -1 if `app_main` trapped).
 * Returns nonzero if `app_main` trapped or returned a nonzero exit code.
 */
int okcore_platform_run(const okcore_platform_config *cfg, int64_t *out_app_exit);

/*
 * Statically linked OkLang application entry points implemented by the .ok app.
 * Every app using this platform defines these three functions.
 */
int ok_fn_app_main(ok_host *ctx, int64_t *ok_out);
int ok_fn_okcore_on_route(ok_host *ctx, int64_t route_tag, int64_t method, int64_t *ok_out);
int ok_fn_okcore_on_job(ok_host *ctx, int64_t job_tag, int64_t job_id,
                        int64_t arg1, int64_t arg2, int64_t *ok_out);

#ifdef __cplusplus
}
#endif

#endif /* OKCORE_PLATFORM_H */
