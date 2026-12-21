/* The front pair as a vendoring project builds it (docs/front.md): only
 * include/ok/front.h and src/ok_front.c, strict warnings as errors, -pthread,
 * no libokcore.a and no feature-test macro on the command line. One request
 * through a real socket proves the copy works; tests/test_front.c covers the
 * behaviour. Prints "ok N - name"; exit status 0 iff all pass. */
#define _POSIX_C_SOURCE 200809L
#include "ok/front.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_run, g_fail;

static void check(const char *name, int ok)
{
    g_run++;
    if (!ok) g_fail++;
    printf("%s %d - %s\n", ok ? "ok" : "not ok", g_run, name);
}

static int handler(ok_front_req *req, ok_front_res *res, void *user)
{
    (void)user;
    if (strcmp(ok_front_req_path(req), "/vendored") != 0) return 404;
    return ok_front_res_send(res, 200, "text/plain; charset=utf-8", "vendored\n", 9);
}

static void *run(void *arg)
{
    static int rc;
    rc = ok_front_run(arg);
    return &rc;
}

int main(void)
{
    static const char request[] = "GET /vendored HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n";
    ok_front_config cfg;
    ok_front *f;
    pthread_t th;
    struct sockaddr_in sa;
    char buf[1024];
    size_t len = 0;
    ssize_t n;
    void *rc = NULL;
    int fd;

    memset(&cfg, 0, sizeof cfg);
    cfg.handler = handler;
    cfg.workers = 2;
    f = ok_front_open(&cfg);
    check("vendored front opens on loopback", f != NULL && ok_front_port(f) != 0);
    if (!f || pthread_create(&th, NULL, run, f) != 0) return 1;

    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(ok_front_port(f));
    fd = socket(AF_INET, SOCK_STREAM, 0);
    check("client connects", fd >= 0 && inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr) == 1 &&
                                 connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0);
    check("request sent", send(fd, request, sizeof request - 1, 0) == (ssize_t)(sizeof request - 1));
    while (len < sizeof buf - 1 && (n = recv(fd, buf + len, sizeof buf - 1 - len, 0)) > 0) len += (size_t)n;
    buf[len] = '\0';
    close(fd);
    check("response is a complete 200",
          !strncmp(buf, "HTTP/1.1 200 OK\r\n", 17) && strstr(buf, "\r\nContent-Length: 9\r\n") &&
              strstr(buf, "\r\nConnection: close\r\n") && len > 9 && !strcmp(buf + len - 9, "vendored\n"));

    ok_front_stop(f);
    check("run returns 0 after stop", pthread_join(th, &rc) == 0 && rc && *(int *)rc == 0);
    ok_front_free(f);
    check("header revision", OK_FRONT_API == 1);
    return g_fail ? 1 : 0;
}
