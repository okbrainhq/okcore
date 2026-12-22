/* app_cli.c - Tiny C11 bootstrap launching the OkLang v0.7 `app_main` application.
 *
 * C does NOT sequence directory scanning, filtering, transforming, or manifest
 * writing: it only sets up the rooted `ok_plat_host`, invokes `ok_fn_app_main`,
 * maps trap/exit status, and guarantees teardown of all platform handles.
 */
#define _POSIX_C_SOURCE 200809L

#include "ok_platform.h"

#include <inttypes.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* Generated header from `./ok header platform/app_main.ok` is passed via -include. */
#ifdef OK_APP_GEN_HEADER
#include OK_APP_GEN_HEADER
#endif

static _Atomic int g_cli_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    atomic_store_explicit(&g_cli_stop, 1, memory_order_relaxed);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--root") != 0) {
        fprintf(stderr, "usage: %s --root <dir>\n", argc > 0 ? argv[0] : "app_cli");
        return 2;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);

    ok_plat_config cfg = ok_plat_config_default();
    cfg.root_path = argv[2];
    cfg.external_cancel = &g_cli_stop;

    ok_plat_host host;
    int init_rc = ok_plat_host_init(&host, &cfg);
    if (init_rc != OK_PLAT_OK) {
        fprintf(stderr, "app_cli: cannot open root '%s' (err=%d)\n", argv[2], init_rc);
        return 2;
    }

    int64_t app_rc = -1;
    int ok_status = ok_fn_app_main(ok_plat_as_host(&host), &app_rc);
    ok_plat_host_destroy(&host);

    if (ok_status != 0) {
        fprintf(stderr, "app_cli: OkLang runtime trap %d\n", ok_status);
        return 3;
    }
    if (app_rc == 0) return 0;
    if (app_rc == 1) {
        fprintf(stderr, "app_cli: cancelled\n");
        return 4;
    }
    fprintf(stderr, "app_cli: application returned error %" PRId64 "\n", app_rc);
    return 1;
}
