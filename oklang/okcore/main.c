/*
 * main.c: Minimal Linux entry point for an OkLang-driven OkCore application.
 *
 * Parses optional CLI host flags and hands full lifecycle control to
 * `ok_fn_app_main` via `okcore_platform_run`.
 */
#include "okcore_platform.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [--port N] [--workers N] [--port-file PATH] [--data-root DIR] [--quiet]\n",
            prog);
    return 2;
}

static int parse_uint(const char *s, unsigned max_v, unsigned *out)
{
    if (!s || s[0] < '0' || s[0] > '9') return -1;
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v > max_v) return -1;
    *out = (unsigned)v;
    return 0;
}

int main(int argc, char **argv)
{
    okcore_platform_config cfg;
    okcore_platform_config_default(&cfg);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            if (parse_uint(argv[++i], 65535u, &cfg.port) != 0) return usage(argv[0]);
        } else if (strcmp(argv[i], "--workers") == 0 && i + 1 < argc) {
            unsigned w = 0;
            if (parse_uint(argv[++i], 16u, &w) != 0) return usage(argv[0]);
            cfg.http_workers = w;
            cfg.inline_http = (w == 0);
        } else if (strcmp(argv[i], "--port-file") == 0 && i + 1 < argc) {
            cfg.port_file = argv[++i];
        } else if (strcmp(argv[i], "--data-root") == 0 && i + 1 < argc) {
            cfg.data_root = argv[++i];
        } else if (strcmp(argv[i], "--quiet") == 0) {
            cfg.print_url = false;
        } else {
            return usage(argv[0]);
        }
    }

    int64_t app_exit = -1;
    int rc = okcore_platform_run(&cfg, &app_exit);
    if (rc != 0) {
        fprintf(stderr, "okcore-app: exited with error (app_exit=%" PRId64 ")\n", app_exit);
        return 1;
    }
    return 0;
}
