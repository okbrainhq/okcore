/*
 * test_adapter.c: Executable C + OkLang v0.7 unit/contract test suite for
 * the reusable Linux OkCore platform adapter (`okcore_platform.c`).
 *
 * Tests:
 *  1. Direct NULL / invalid / expired Host context traps (nonzero adapter status).
 *  2. Cross-scope Host misuse from APP scope (via OkLang functions -> trap 8).
 *  3. Invalid route/job registrations, duplicate checks, multi-method same path,
 *     and post-serve state checks (inside `test_scopes.ok` `app_main`).
 *  4. Cross-scope Host misuse from REQ scope (route handlers hitting trap 8 ->
 *     clean HTTP 500 without crashing server) and JOB scope (job workers trying
 *     to re-enter `job_start` or touch `res_*` hitting trap 8 -> clean `failed`
 *     job state without crashing worker threads).
 *  5. Unknown route (404), wrong method (405 + Allow), valid GET & POST on same
 *     path, and graceful shutdown on ephemeral loopback.
 */
#define _POSIX_C_SOURCE 200809L

#include "ok_platform.h"
#include "okcore_platform.h"
#include "test_scopes_gen.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, (msg)); \
        g_failures++; \
    } \
} while (0)

typedef struct ready_sync {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool ready;
    unsigned port;
} ready_sync;

static void on_server_ready(unsigned port, void *user)
{
    ready_sync *s = (ready_sync *)user;
    pthread_mutex_lock(&s->mu);
    s->port = port;
    s->ready = true;
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
}

static int http_roundtrip(unsigned port, const char *method, const char *path,
                          int *out_status, char *out_resp, size_t cap)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return -1;
    }

    char req[512];
    int n = snprintf(req, sizeof req,
                     "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nConnection: close\r\n\r\n",
                     method, path, port);
    if (n <= 0 || (size_t)n >= sizeof req) {
        close(fd);
        return -1;
    }
    size_t sent = 0;
    while (sent < (size_t)n) {
        ssize_t w = write(fd, req + sent, (size_t)n - sent);
        if (w <= 0) {
            close(fd);
            return -1;
        }
        sent += (size_t)w;
    }

    size_t total = 0;
    while (total + 1 < cap) {
        ssize_t r = read(fd, out_resp + total, cap - 1 - total);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (r == 0) break;
        total += (size_t)r;
    }
    out_resp[total] = '\0';
    close(fd);

    int status = 0;
    if (sscanf(out_resp, "HTTP/1.%*d %d", &status) != 1) return -1;
    *out_status = status;
    return 0;
}

static int extract_int_field(const char *resp, const char *field_prefix, int64_t *out)
{
    const char *p = strstr(resp, field_prefix);
    if (!p) return -1;
    p += strlen(field_prefix);
    char *end = NULL;
    long long v = strtoll(p, &end, 10);
    if (end == p) return -1;
    *out = (int64_t)v;
    return 0;
}

static void sleep_ms(long ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void test_null_and_bogus_contexts(void)
{
    int64_t out_i = 123;
    bool out_b = true;
    ok_rec_OkJobStatus out_st;
    memset(&out_st, 0, sizeof out_st);

    /* NULL host context must return nonzero adapter status (trap 8) and leave out untouched. */
    CHECK(ok_host_okcore_app_port(NULL, &out_i) != 0 && out_i == 123,
          "NULL ctx to app_port traps");
    CHECK(ok_host_okcore_route_register(NULL, OKCORE_METHOD_GET, "/x", 1, &out_i) != 0,
          "NULL ctx to route_register traps");
    CHECK(ok_host_okcore_req_method_code(NULL, &out_i) != 0,
          "NULL ctx to req_method_code traps");
    CHECK(ok_host_okcore_job_is_cancelled(NULL, &out_b) != 0 && out_b == true,
          "NULL ctx to job_is_cancelled traps");
    CHECK(ok_host_okcore_job_status(NULL, 1, &out_st) != 0,
          "NULL ctx to job_status traps");

    /* Bogus/zeroed stack memory pretending to be ok_host must trap. */
    uint64_t bogus[8] = {0};
    ok_host *fake = (ok_host *)(void *)bogus;
    CHECK(ok_fn_probe_req_from_app(fake, &out_i) == 8,
          "bogus ctx in OkLang probe_req_from_app yields trap 8");
    CHECK(ok_fn_probe_res_from_app(fake, &out_i) == 8,
          "bogus ctx in OkLang probe_res_from_app yields trap 8");
    CHECK(ok_fn_probe_job_from_app(fake, &out_i) == 8,
          "bogus ctx in OkLang probe_job_from_app yields trap 8");
    CHECK(ok_fn_probe_progress_from_app(fake, &out_i) == 8,
          "bogus ctx in OkLang probe_progress_from_app yields trap 8");
    CHECK(ok_fn_probe_wait_from_app(fake, &out_i) == 8,
          "bogus ctx in OkLang probe_wait_from_app yields trap 8");

    /* A valid platform-only Host is not an OkCore scope. */
    ok_plat_host plat;
    CHECK(ok_plat_host_init(&plat, NULL) == OK_PLAT_OK, "platform-only host");
    ok_host *foreign = ok_plat_as_host(&plat);
    CHECK(ok_host_okcore_app_port(foreign, &out_i) != 0, "platform-only ctx to app_port traps");
    CHECK(ok_fn_probe_req_from_app(foreign, &out_i) == 8, "platform-only ctx to req_* traps");
    CHECK(ok_fn_probe_job_from_app(foreign, &out_i) == 8, "platform-only ctx to job_* traps");
    ok_plat_host_destroy(&plat);
}

static void *client_thread_fn(void *arg)
{
    ready_sync *s = (ready_sync *)arg;
    pthread_mutex_lock(&s->mu);
    while (!s->ready) {
        pthread_cond_wait(&s->cv, &s->mu);
    }
    unsigned port = s->port;
    pthread_mutex_unlock(&s->mu);

    char resp[4096];
    int status = 0;

    /* Valid GET /ok and POST /ok on same path. */
    CHECK(http_roundtrip(port, "GET", "/ok", &status, resp, sizeof resp) == 0 && status == 200,
          "GET /ok returns 200");
    CHECK(strstr(resp, "\"ok\":true") != NULL, "GET /ok returns JSON ok:true");

    CHECK(http_roundtrip(port, "POST", "/ok", &status, resp, sizeof resp) == 0 && status == 202,
          "POST /ok returns 202 and starts job");
    int64_t good_job_id = 0;
    CHECK(extract_int_field(resp, "\"job_id\":", &good_job_id) == 0 && good_job_id > 0,
          "POST /ok returns positive job_id");

    /* Unknown path -> 404; wrong method -> 405 with Allow. */
    CHECK(http_roundtrip(port, "GET", "/nope", &status, resp, sizeof resp) == 0 && status == 404,
          "GET /nope returns 404");
    CHECK(http_roundtrip(port, "DELETE", "/ok", &status, resp, sizeof resp) == 0 && status == 405,
          "DELETE /ok returns 405");
    CHECK(strstr(resp, "Allow: GET, HEAD, POST") != NULL,
          "405 response carries Allow: GET, HEAD, POST");
    CHECK(http_roundtrip(port, "GET", "/stop", &status, resp, sizeof resp) == 0 && status == 405,
          "GET /stop (POST-only) returns 405");
    CHECK(strstr(resp, "Allow: POST") != NULL,
          "405 on POST-only route carries Allow: POST");

    /* REQ-scope violation probes must trap cleanly into HTTP 500 without crashing server. */
    CHECK(http_roundtrip(port, "GET", "/trap/reg", &status, resp, sizeof resp) == 0 && status == 500,
          "REQ calling route_register traps -> 500");
    CHECK(http_roundtrip(port, "GET", "/trap/serve", &status, resp, sizeof resp) == 0 && status == 500,
          "REQ calling app_serve traps -> 500");
    CHECK(http_roundtrip(port, "GET", "/trap/progress", &status, resp, sizeof resp) == 0 && status == 500,
          "REQ calling job_report_progress traps -> 500");
    CHECK(http_roundtrip(port, "GET", "/trap/shutdown", &status, resp, sizeof resp) == 0 && status == 500,
          "REQ calling app_shutdown traps -> 500");

    /* Server must still be healthy after trapped requests. */
    CHECK(http_roundtrip(port, "GET", "/ok", &status, resp, sizeof resp) == 0 && status == 200,
          "GET /ok still returns 200 after REQ traps");

    /* JOB-scope violation probes must trap cleanly into FAILED state (4) without crashing workers. */
    int64_t trap_job1 = 0, trap_job2 = 0, trap_job3 = 0, trap_job4 = 0;
    CHECK(http_roundtrip(port, "POST", "/trap/job_reentry", &status, resp, sizeof resp) == 0 && status == 202,
          "POST /trap/job_reentry starts trap job 1");
    CHECK(extract_int_field(resp, "\"job_id\":", &trap_job1) == 0 && trap_job1 > 0,
          "trap job 1 id extracted");

    CHECK(http_roundtrip(port, "POST", "/trap/job_res", &status, resp, sizeof resp) == 0 && status == 202,
          "POST /trap/job_res starts trap job 2");
    CHECK(extract_int_field(resp, "\"job_id\":", &trap_job2) == 0 && trap_job2 > 0,
          "trap job 2 id extracted");

    CHECK(http_roundtrip(port, "POST", "/trap/job_serve", &status, resp, sizeof resp) == 0 && status == 202,
          "POST /trap/job_serve starts trap job 3");
    CHECK(extract_int_field(resp, "\"job_id\":", &trap_job3) == 0 && trap_job3 > 0,
          "trap job 3 id extracted");

    CHECK(http_roundtrip(port, "POST", "/trap/job_route", &status, resp, sizeof resp) == 0 && status == 202,
          "POST /trap/job_route starts trap job 4");
    CHECK(extract_int_field(resp, "\"job_id\":", &trap_job4) == 0 && trap_job4 > 0,
          "trap job 4 id extracted");

    /* Poll good job -> DONE (3), and all 4 trap jobs -> FAILED (4). */
    int64_t st_good = 0, st_t1 = 0, st_t2 = 0, st_t3 = 0, st_t4 = 0;
    for (int attempt = 0; attempt < 100; attempt++) {
        char path[64];
        snprintf(path, sizeof path, "/job?id=%" PRId64, good_job_id);
        if (http_roundtrip(port, "GET", path, &status, resp, sizeof resp) == 0 && status == 200) {
            (void)extract_int_field(resp, "\"state\":", &st_good);
        }
        snprintf(path, sizeof path, "/job?id=%" PRId64, trap_job1);
        if (http_roundtrip(port, "GET", path, &status, resp, sizeof resp) == 0 && status == 200) {
            (void)extract_int_field(resp, "\"state\":", &st_t1);
        }
        snprintf(path, sizeof path, "/job?id=%" PRId64, trap_job2);
        if (http_roundtrip(port, "GET", path, &status, resp, sizeof resp) == 0 && status == 200) {
            (void)extract_int_field(resp, "\"state\":", &st_t2);
        }
        snprintf(path, sizeof path, "/job?id=%" PRId64, trap_job3);
        if (http_roundtrip(port, "GET", path, &status, resp, sizeof resp) == 0 && status == 200) {
            (void)extract_int_field(resp, "\"state\":", &st_t3);
        }
        snprintf(path, sizeof path, "/job?id=%" PRId64, trap_job4);
        if (http_roundtrip(port, "GET", path, &status, resp, sizeof resp) == 0 && status == 200) {
            (void)extract_int_field(resp, "\"state\":", &st_t4);
        }
        if (st_good == OKCORE_JOB_DONE &&
            st_t1 == OKCORE_JOB_FAILED &&
            st_t2 == OKCORE_JOB_FAILED &&
            st_t3 == OKCORE_JOB_FAILED &&
            st_t4 == OKCORE_JOB_FAILED) {
            break;
        }
        sleep_ms(15);
    }
    CHECK(st_good == OKCORE_JOB_DONE, "normal job finished DONE");
    CHECK(st_t1 == OKCORE_JOB_FAILED, "JOB calling job_start (re-entry) trapped -> FAILED");
    CHECK(st_t2 == OKCORE_JOB_FAILED, "JOB calling res_send_text trapped -> FAILED");
    CHECK(st_t3 == OKCORE_JOB_FAILED, "JOB calling app_serve trapped -> FAILED");
    CHECK(st_t4 == OKCORE_JOB_FAILED, "JOB calling route_register trapped -> FAILED");

    /* Request graceful shutdown via POST /stop -> 204. */
    CHECK(http_roundtrip(port, "POST", "/stop", &status, resp, sizeof resp) == 0 && status == 204,
          "POST /stop returns 204 and stops server");

    return NULL;
}

int main(void)
{
    test_null_and_bogus_contexts();

    ready_sync sync;
    memset(&sync, 0, sizeof sync);
    pthread_mutex_init(&sync.mu, NULL);
    pthread_cond_init(&sync.cv, NULL);

    pthread_t client_tid;
    CHECK(pthread_create(&client_tid, NULL, client_thread_fn, &sync) == 0,
          "spawn loopback test client thread");

    okcore_platform_config cfg;
    okcore_platform_config_default(&cfg);
    cfg.port = 0;
    cfg.http_workers = 2;
    cfg.install_signals = false;
    cfg.print_url = false;
    cfg.on_ready = on_server_ready;
    cfg.ready_user = &sync;

    int64_t app_exit = -1;
    int rc = okcore_platform_run(&cfg, &app_exit);
    CHECK(rc == 0 && app_exit == 0,
          "okcore_platform_run(test_scopes.ok) completed cleanly with exit 0");

    pthread_join(client_tid, NULL);
    pthread_cond_destroy(&sync.cv);
    pthread_mutex_destroy(&sync.mu);

    if (g_failures != 0) {
        fprintf(stderr, "test_adapter: FAILED (%d failures)\n", g_failures);
        return 1;
    }
    printf("test_adapter: PASS (all contract, scope, lifetime, re-entry, route and job checks passed)\n");
    return 0;
}
