/* test_platform.c - Comprehensive functionality, isolation, limit, trap,
 * cancellation, bridge, and multi-module OkLang v0.7 platform test suite.
 *
 * Links BOTH `app_main.ok` and `test_bridge.ok` (both `use ok_plat;`) into one
 * executable to prove pure-declaration `ok_plat.ok` sharing across roots.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* O_NOFOLLOW alongside _POSIX_C_SOURCE on Darwin */
#endif

#include "ok_platform.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef OK_APP_GEN_HEADER
#include OK_APP_GEN_HEADER
#endif
#ifdef OK_TEST_GEN_HEADER
#include OK_TEST_GEN_HEADER
#endif

static int g_failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_failures++; \
        return; \
    } \
} while (0)

#define CHECK_EQ(a, b) do { \
    int64_t _a = (int64_t)(a); \
    int64_t _b = (int64_t)(b); \
    if (_a != _b) { \
        fprintf(stderr, "FAIL %s:%d: %s (%" PRId64 ") != %s (%" PRId64 ")\n", \
                __FILE__, __LINE__, #a, _a, #b, _b); \
        g_failures++; \
        return; \
    } \
} while (0)

/* ---------- Documented domain bridge fixture (OkPhotos pattern) ---------- */

#define DEMO_DOMAIN_TAG UINT64_C(0x44454D4F54414731) /* "DEMOTAG1" */

typedef struct demo_domain_ctx {
    ok_plat_bridge bridge; /* MUST be first member */
    int event_count;
    int64_t last_code;
    int64_t last_val;
    int cancel_after;      /* if > 0, cancels bound plat host once event_count reaches this */
} demo_domain_ctx;

int ok_host_dom_record_event(ok_host *ctx, int64_t code, int64_t val, int64_t *ok_out) {
    if (!ok_out) return 1;
    demo_domain_ctx *dom = (demo_domain_ctx *)ok_plat_domain_from_ctx(ctx, DEMO_DOMAIN_TAG);
    if (!dom) return 1; /* wrong domain tag or corrupt bridge -> OkLang trap 8 */
    dom->event_count++;
    dom->last_code = code;
    dom->last_val = val;
    if (dom->cancel_after > 0 && dom->event_count >= dom->cancel_after && dom->bridge.plat) {
        ok_plat_host_cancel(dom->bridge.plat);
    }
    *ok_out = dom->event_count;
    return 0;
}

/* ---------- Synthetic private temp filesystem helpers ---------- */

static int count_open_fds(void) {
#if defined(__APPLE__)
    DIR *d = opendir("/dev/fd");
#else
    DIR *d = opendir("/proc/self/fd");
#endif
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) n++;
    }
    closedir(d);
    return n - 1; /* exclude opendir's own fd */
}

static void rm_tree_fd(int dirfd) {
    int dupfd = dup(dirfd);
    if (dupfd < 0) return;
    DIR *d = fdopendir(dupfd);
    if (!d) {
        close(dupfd);
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        struct stat st;
        if (fstatat(dirfd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            int sub = openat(dirfd, e->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub >= 0) {
                rm_tree_fd(sub);
                close(sub);
            }
            (void)unlinkat(dirfd, e->d_name, AT_REMOVEDIR);
        } else {
            (void)unlinkat(dirfd, e->d_name, 0);
        }
    }
    closedir(d);
}

static void rm_tree_path(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        rm_tree_fd(fd);
        close(fd);
    }
    (void)rmdir(path);
}

static bool write_host_file(const char *path, const char *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        off += (size_t)n;
    }
    close(fd);
    return true;
}

static bool read_host_file(const char *path, char *buf, size_t cap, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t total = 0;
    for (;;) {
        if (total >= cap) {
            close(fd);
            return false;
        }
        ssize_t n = read(fd, buf + total, cap - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (n == 0) break;
        total += (size_t)n;
    }
    close(fd);
    *out_len = total;
    return true;
}

static void make_path(char *out, size_t cap, const char *a, const char *b) {
    int n = snprintf(out, cap, "%s/%s", a, b);
    if (n < 0 || (size_t)n >= cap) abort();
}

/* ---------- 1. Bounded memory (MEM) functionality ---------- */

static void test_mem_functionality(void) {
    ok_plat_host host;
    CHECK_EQ(ok_plat_host_init(&host, NULL), OK_PLAT_OK);

    int64_t z = ok_plat_mem_alloc(&host, 0);
    CHECK(z > 0);
    CHECK_EQ(ok_plat_mem_len(&host, z), 0);
    CHECK_EQ(ok_plat_mem_get(&host, z, 0), OK_PLAT_ERR_INVAL);
    CHECK_EQ(ok_plat_mem_resize(&host, z, 10), 10);
    for (int64_t i = 0; i < 10; i++) CHECK_EQ(ok_plat_mem_get(&host, z, i), 0);

    CHECK_EQ(ok_plat_mem_set(&host, z, 0, 255), OK_PLAT_OK);
    CHECK_EQ(ok_plat_mem_set(&host, z, 1, 0), OK_PLAT_OK);
    CHECK_EQ(ok_plat_mem_set(&host, z, 2, -1), OK_PLAT_ERR_INVAL);
    CHECK_EQ(ok_plat_mem_set(&host, z, 2, 256), OK_PLAT_ERR_INVAL);
    CHECK_EQ(ok_plat_mem_set(&host, z, 10, 1), OK_PLAT_ERR_INVAL);
    CHECK_EQ(ok_plat_mem_get(&host, z, 0), 255);

    /* Text write/match + resize + overlapping self-copy */
    CHECK_EQ(ok_plat_mem_write_text(&host, z, 0, "abcdef"), 6);
    CHECK_EQ(ok_plat_mem_write_text(&host, z, 6, "12345"), OK_PLAT_ERR_TOO_SMALL);
    CHECK_EQ(ok_plat_mem_match_text(&host, z, 0, 6, "abcdef"), 1);
    CHECK_EQ(ok_plat_mem_match_text(&host, z, 0, 6, "abcdeg"), 0);
    CHECK_EQ(ok_plat_mem_copy(&host, z, 2, z, 0, 4), 4);
    CHECK_EQ(ok_plat_mem_match_text(&host, z, 0, 6, "ababcd"), 1);

    /* Shrink and grow zero-fills tail */
    CHECK_EQ(ok_plat_mem_resize(&host, z, 3), 3);
    CHECK_EQ(ok_plat_mem_match_text(&host, z, 0, 3, "aba"), 1);
    CHECK_EQ(ok_plat_mem_resize(&host, z, 6), 6);
    CHECK_EQ(ok_plat_mem_get(&host, z, 3), 0);
    CHECK_EQ(ok_plat_mem_get(&host, z, 5), 0);

    /* Bytes bridge + C view */
    uint8_t src[4] = { 10, 20, 30, 40 };
    uint8_t dst[4] = { 0, 0, 0, 0 };
    CHECK_EQ(ok_plat_mem_from_bytes(&host, z, 1, src, 4, 0, 4), 4);
    uint8_t *vptr = NULL;
    int64_t vlen = -1;
    CHECK_EQ(ok_plat_mem_view(&host, z, &vptr, &vlen), OK_PLAT_OK);
    CHECK_EQ(vlen, 6);
    CHECK_EQ(vptr[1], 10);
    CHECK_EQ(vptr[4], 40);
    CHECK_EQ(ok_plat_mem_to_bytes(&host, z, 1, dst, 4, 0, 4), 4);
    CHECK(memcmp(src, dst, 4) == 0);

    /* Free and double-free */
    CHECK_EQ(ok_plat_mem_free(&host, z), OK_PLAT_OK);
    CHECK_EQ(ok_plat_mem_free(&host, z), OK_PLAT_ERR_HANDLE);
    CHECK_EQ(ok_plat_mem_len(&host, z), OK_PLAT_ERR_HANDLE);

    ok_plat_stats st;
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_mem_handles, 0);
    CHECK_EQ(st.used_mem_bytes, 0);

    ok_plat_host_destroy(&host);
}

/* ---------- 2. Dynamic Int list (LIST) functionality ---------- */

static void test_list_functionality(void) {
    ok_plat_host host;
    CHECK_EQ(ok_plat_host_init(&host, NULL), OK_PLAT_OK);

    int64_t out = -999;
    CHECK_EQ(ok_fn_t_negative_list_values(ok_plat_as_host(&host), &out), 0);
    CHECK_EQ(out, 0);

    /* Verify C list_view and automatic growth from 0 initial capacity */
    int64_t lst = ok_plat_list_new(&host, 0);
    CHECK(lst > 0);
    for (int64_t i = 0; i < 40; i++) {
        CHECK_EQ(ok_plat_list_push(&host, lst, i * 3 - 50), i + 1);
    }
    int64_t *items = NULL;
    int64_t nitems = 0;
    CHECK_EQ(ok_plat_list_view(&host, lst, &items, &nitems), OK_PLAT_OK);
    CHECK_EQ(nitems, 40);
    CHECK_EQ(items[0], -50);
    CHECK_EQ(items[39], 39 * 3 - 50);
    CHECK_EQ(ok_plat_list_free(&host, lst), OK_PLAT_OK);

    ok_plat_stats st;
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_list_handles, 0);
    CHECK_EQ(st.used_list_items, 0);

    ok_plat_host_destroy(&host);
}

/* ---------- 3. Rooted file & directory functionality ---------- */

static void test_file_and_dir_functionality(const char *base_tmp) {
    char root[PATH_MAX];
    make_path(root, sizeof root, base_tmp, "func_root");
    CHECK_EQ(mkdir(root, 0700), 0);

    ok_plat_config cfg = ok_plat_config_default();
    cfg.root_path = root;
    ok_plat_host host;
    CHECK_EQ(ok_plat_host_init(&host, &cfg), OK_PLAT_OK);

    /* mkdir + exclusive create + no accidental overwrite */
    CHECK_EQ(ok_plat_mkdir(&host, "sub"), OK_PLAT_OK);
    CHECK_EQ(ok_plat_mkdir(&host, "sub"), OK_PLAT_ERR_EXISTS);

    int64_t f = ok_plat_file_create(&host, "sub/hello_world_long_name.bin");
    CHECK(f > 0);
    CHECK_EQ(ok_plat_file_create(&host, "sub/hello_world_long_name.bin"), OK_PLAT_ERR_EXISTS);

    int64_t m = ok_plat_mem_alloc(&host, 16);
    CHECK(m > 0);
    CHECK_EQ(ok_plat_mem_write_text(&host, m, 0, "0123456789abcdef"), 16);
    CHECK_EQ(ok_plat_file_write(&host, f, m, 0, 0, 16), 16);
    CHECK_EQ(ok_plat_file_sync(&host, f), OK_PLAT_OK);
    CHECK_EQ(ok_plat_file_size(&host, f), 16);

    int raw_fd = -1;
    uint32_t raw_mode = 0;
    CHECK_EQ(ok_plat_file_fd(&host, f, &raw_fd, &raw_mode), OK_PLAT_OK);
    CHECK(raw_fd >= 0);
    CHECK_EQ(raw_mode, OK_PLAT_OPEN_RW);
    CHECK_EQ(ok_plat_file_close(&host, f), OK_PLAT_OK);

    /* Open READ: cannot write; open WRITE: cannot read and NEVER truncates */
    int64_t fr = ok_plat_file_open(&host, "sub/hello_world_long_name.bin", OK_PLAT_OPEN_READ);
    CHECK(fr > 0);
    CHECK_EQ(ok_plat_file_write(&host, fr, m, 0, 0, 4), OK_PLAT_ERR_DENIED);
    int64_t rb = ok_plat_mem_alloc(&host, 16);
    CHECK(rb > 0);
    CHECK_EQ(ok_plat_file_read(&host, fr, rb, 4, 0, 6), 6);
    CHECK_EQ(ok_plat_mem_match_text(&host, rb, 0, 6, "456789"), 1);
    CHECK_EQ(ok_plat_file_read(&host, fr, rb, 100, 0, 4), 0); /* EOF */
    CHECK_EQ(ok_plat_file_close(&host, fr), OK_PLAT_OK);

    int64_t fw = ok_plat_file_open(&host, "sub/hello_world_long_name.bin", OK_PLAT_OPEN_WRITE);
    CHECK(fw > 0);
    CHECK_EQ(ok_plat_file_read(&host, fw, rb, 0, 0, 4), OK_PLAT_ERR_DENIED);
    CHECK_EQ(ok_plat_file_size(&host, fw), 16); /* NOT truncated! */
    CHECK_EQ(ok_plat_file_close(&host, fw), OK_PLAT_OK);

    /* Open missing file -> NOT_FOUND */
    CHECK_EQ(ok_plat_file_open(&host, "sub/missing.bin", OK_PLAT_OPEN_READ), OK_PLAT_ERR_NOT_FOUND);

    /* MEM-based path APIs */
    int64_t pbuf = ok_plat_mem_alloc(&host, 16);
    CHECK_EQ(ok_plat_mem_write_text(&host, pbuf, 0, "sub/sub2"), 8);
    CHECK_EQ(ok_plat_mkdir_mem(&host, pbuf, 0, 8), OK_PLAT_OK);
    int64_t d2 = ok_plat_dir_open_mem(&host, pbuf, 0, 8);
    CHECK(d2 > 0);
    CHECK_EQ(ok_plat_dir_close(&host, d2), OK_PLAT_OK);

    /* Directory iteration: TOO_SMALL preserves pending entry, and two cursors are independent */
    int64_t d_a = ok_plat_dir_open(&host, "sub");
    int64_t d_b = ok_plat_dir_open(&host, "sub");
    CHECK(d_a > 0 && d_b > 0);
    int64_t tiny = ok_plat_mem_alloc(&host, 2);
    int count_a = 0, count_b = 0, saw_too_small = 0;
    for (;;) {
        ok_plat_dir_entry e = ok_plat_dir_next(&host, d_a, tiny);
        if (e.status == OK_PLAT_ERR_TOO_SMALL) {
            saw_too_small++;
            CHECK_EQ(ok_plat_mem_resize(&host, tiny, e.name_len), e.name_len);
            continue;
        }
        CHECK(e.status >= 0);
        if (e.status == 0) break;
        count_a++;
    }
    CHECK(saw_too_small >= 1);
    CHECK_EQ(count_a, 2); /* hello_world_long_name.bin + sub2 */

    for (;;) {
        ok_plat_dir_entry e = ok_plat_dir_next(&host, d_b, tiny);
        CHECK(e.status >= 0);
        if (e.status == 0) break;
        count_b++;
    }
    CHECK_EQ(count_b, 2);

    /* Root dir open with "" and "." */
    int64_t dr1 = ok_plat_dir_open(&host, "");
    int64_t dr2 = ok_plat_dir_open(&host, ".");
    CHECK(dr1 > 0 && dr2 > 0);
    CHECK_EQ(ok_plat_dir_close(&host, dr1), OK_PLAT_OK);
    CHECK_EQ(ok_plat_dir_close(&host, dr2), OK_PLAT_OK);

    ok_plat_host_destroy(&host);
}

/* ---------- 4. Path confinement & root isolation ---------- */

static void test_path_isolation(const char *base_tmp) {
    char sandbox[PATH_MAX], root[PATH_MAX], out_dir[PATH_MAX];
    char p1[PATH_MAX], p2[PATH_MAX];
    make_path(sandbox, sizeof sandbox, base_tmp, "iso_box");
    CHECK_EQ(mkdir(sandbox, 0700), 0);
    make_path(root, sizeof root, sandbox, "root");
    CHECK_EQ(mkdir(root, 0700), 0);
    make_path(out_dir, sizeof out_dir, sandbox, "outside_dir");
    CHECK_EQ(mkdir(out_dir, 0700), 0);

    make_path(p1, sizeof p1, sandbox, "outside.txt");
    CHECK(write_host_file(p1, "SECRET", 6));
    make_path(p1, sizeof p1, out_dir, "secret.txt");
    CHECK(write_host_file(p1, "SECRET2", 7));

    make_path(p1, sizeof p1, root, "inbox");
    CHECK_EQ(mkdir(p1, 0700), 0);
    make_path(p1, sizeof p1, root, "inbox/existing.dat");
    CHECK(write_host_file(p1, "KEEP", 4));

    make_path(p1, sizeof p1, root, "link_file");
    CHECK_EQ(symlink("../outside.txt", p1), 0);
    make_path(p1, sizeof p1, root, "link_dir");
    CHECK_EQ(symlink("../outside_dir", p1), 0);
    make_path(p1, sizeof p1, root, "dangling_link");
    CHECK_EQ(symlink("../never_created.txt", p1), 0);
    make_path(p1, sizeof p1, root, "pipe.fifo");
    CHECK_EQ(mkfifo(p1, 0600), 0);

    ok_plat_config cfg = ok_plat_config_default();
    cfg.root_path = root;
    ok_plat_host host;
    CHECK_EQ(ok_plat_host_init(&host, &cfg), OK_PLAT_OK);

    int64_t out = -999;
    CHECK_EQ(ok_fn_t_path_confinement(ok_plat_as_host(&host), &out), 0);
    CHECK_EQ(out, 0);

    /* Dangling symlink MUST NOT have created target outside root */
    make_path(p2, sizeof p2, sandbox, "never_created.txt");
    struct stat st;
    CHECK(lstat(p2, &st) != 0 && errno == ENOENT);

    /* FIFO open in any mode must fail immediately with ERR_TYPE (never block!) */
    CHECK_EQ(ok_plat_file_open(&host, "pipe.fifo", OK_PLAT_OPEN_READ), OK_PLAT_ERR_TYPE);
    CHECK_EQ(ok_plat_file_open(&host, "pipe.fifo", OK_PLAT_OPEN_WRITE), OK_PLAT_ERR_TYPE);
    CHECK_EQ(ok_plat_file_open(&host, "pipe.fifo", OK_PLAT_OPEN_RW), OK_PLAT_ERR_TYPE);

    /* Type mismatches */
    CHECK_EQ(ok_plat_file_open(&host, "inbox", OK_PLAT_OPEN_READ), OK_PLAT_ERR_TYPE);
    CHECK_EQ(ok_plat_dir_open(&host, "inbox/existing.dat"), OK_PLAT_ERR_TYPE);

    /* Trailing slash and component limits */
    CHECK_EQ(ok_plat_file_open(&host, "inbox/existing.dat/", OK_PLAT_OPEN_READ), OK_PLAT_ERR_PATH);
    CHECK_EQ(ok_plat_mkdir(&host, "../escape_dir"), OK_PLAT_ERR_PATH);
    CHECK_EQ(ok_plat_mkdir(&host, "link_dir/escape_sub"), OK_PLAT_ERR_PATH);

    ok_plat_host_destroy(&host);

    /* Host without root rejects all file/dir ops with ERR_DENIED */
    ok_plat_host no_root;
    CHECK_EQ(ok_plat_host_init(&no_root, NULL), OK_PLAT_OK);
    CHECK_EQ(ok_plat_file_open(&no_root, "a", OK_PLAT_OPEN_READ), OK_PLAT_ERR_DENIED);
    CHECK_EQ(ok_plat_file_create(&no_root, "a"), OK_PLAT_ERR_DENIED);
    CHECK_EQ(ok_plat_dir_open(&no_root, ""), OK_PLAT_ERR_DENIED);
    CHECK_EQ(ok_plat_mkdir(&no_root, "a"), OK_PLAT_ERR_DENIED);
    CHECK(ok_plat_mem_alloc(&no_root, 8) > 0);
    ok_plat_host_destroy(&no_root);
}

/* ---------- 5. Token scope, generation, isolated callback, cross-host ---------- */

static void test_token_scope_generation_cross_host(const char *base_tmp) {
    char root[PATH_MAX];
    make_path(root, sizeof root, base_tmp, "tok_root");
    CHECK_EQ(mkdir(root, 0700), 0);

    ok_plat_config cfg = ok_plat_config_default();
    cfg.root_path = root;

    ok_plat_host host_a, host_b, child;
    CHECK_EQ(ok_plat_host_init(&host_a, &cfg), OK_PLAT_OK);
    CHECK_EQ(ok_plat_host_init(&host_b, &cfg), OK_PLAT_OK);
    CHECK_EQ(ok_plat_host_init_child(&child, &host_a, NULL), OK_PLAT_OK);

    /* Scope escape + ABA + wrong-type inside .ok */
    int64_t out = -999;
    CHECK_EQ(ok_fn_t_scope_escape_check(ok_plat_as_host(&host_a), &out), 0);
    CHECK_EQ(out, 0);

    /* Forged / zero / negative tokens */
    CHECK_EQ(ok_plat_mem_len(&host_a, 0), OK_PLAT_ERR_HANDLE);
    CHECK_EQ(ok_plat_mem_len(&host_a, -1), OK_PLAT_ERR_HANDLE);
    CHECK_EQ(ok_plat_mem_len(&host_a, INT64_MAX), OK_PLAT_ERR_HANDLE);

    /* Isolated callback scope */
    int64_t outer_mem = ok_plat_mem_alloc(&host_a, 32);
    CHECK(outer_mem > 0);
    CHECK_EQ(ok_plat_scope_enter_isolated(&host_a), 1);
    int64_t cb_tok = -999;
    CHECK_EQ(ok_fn_t_isolated_callback(ok_plat_as_host(&host_a), outer_mem, &cb_tok), 0);
    CHECK(cb_tok > 0);
    CHECK_EQ(ok_plat_scope_exit(&host_a), OK_PLAT_OK);
    /* cb_tok must now be reaped, outer_mem visible again */
    CHECK_EQ(ok_plat_mem_len(&host_a, cb_tok), OK_PLAT_ERR_HANDLE);
    CHECK_EQ(ok_plat_mem_len(&host_a, outer_mem), 32);
    ok_plat_stats st;
    CHECK_EQ(ok_plat_get_stats(&host_a, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_mem_handles, 1);
    CHECK_EQ(st.used_mem_bytes, 32);

    /* Cross-host token rejection (independent host_b AND child host) */
    int64_t a_list = ok_plat_list_new(&host_a, 4);
    int64_t a_file = ok_plat_file_create(&host_a, "owner_a.txt");
    int64_t a_dir = ok_plat_dir_open(&host_a, "");
    CHECK(a_list > 0 && a_file > 0 && a_dir > 0);

    out = -999;
    CHECK_EQ(ok_fn_t_cross_host_probe(ok_plat_as_host(&host_b), outer_mem, a_list, a_file, a_dir, &out), 0);
    CHECK_EQ(out, 0);

    out = -999;
    CHECK_EQ(ok_fn_t_cross_host_probe(ok_plat_as_host(&child), outer_mem, a_list, a_file, a_dir, &out), 0);
    CHECK_EQ(out, 0);

    /* Bit-flipped valid token rejected */
    CHECK_EQ(ok_plat_mem_len(&host_a, outer_mem ^ 1), OK_PLAT_ERR_HANDLE);
    CHECK_EQ(ok_plat_mem_len(&host_a, outer_mem ^ (INT64_C(1) << 12)), OK_PLAT_ERR_HANDLE);
    CHECK_EQ(ok_plat_mem_len(&host_a, outer_mem ^ (INT64_C(1) << 39)), OK_PLAT_ERR_HANDLE);

    /* Host A handles still intact */
    CHECK_EQ(ok_plat_mem_len(&host_a, outer_mem), 32);
    CHECK_EQ(ok_plat_list_len(&host_a, a_list), 0);
    CHECK_EQ(ok_plat_file_size(&host_a, a_file), 0);

    ok_plat_host_destroy(&child);
    ok_plat_host_destroy(&host_b);
    ok_plat_host_destroy(&host_a);
}

/* ---------- 6. Resource & quota limits ---------- */

static void test_limits(const char *base_tmp) {
    char root[PATH_MAX];
    make_path(root, sizeof root, base_tmp, "lim_root");
    CHECK_EQ(mkdir(root, 0700), 0);

    ok_plat_config cfg = ok_plat_config_default();
    cfg.root_path = root;
    cfg.max_mem_handles = 2;
    cfg.max_mem_bytes = 64;
    cfg.max_single_alloc = 40;
    cfg.max_list_handles = 2;
    cfg.max_list_items_single = 3;
    cfg.max_list_items_total = 4;
    cfg.max_file_handles = 2;
    cfg.max_file_bytes = 16;
    cfg.max_dir_handles = 2;
    cfg.max_dir_entries = 2;
    cfg.max_call_depth = 1;

    ok_plat_host host;
    CHECK_EQ(ok_plat_host_init(&host, &cfg), OK_PLAT_OK);

    /* MEM limits */
    CHECK_EQ(ok_plat_mem_alloc(&host, 41), OK_PLAT_ERR_LIMIT);
    int64_t m1 = ok_plat_mem_alloc(&host, 40);
    CHECK(m1 > 0);
    CHECK_EQ(ok_plat_mem_alloc(&host, 25), OK_PLAT_ERR_LIMIT);
    int64_t m2 = ok_plat_mem_alloc(&host, 24);
    CHECK(m2 > 0);
    CHECK_EQ(ok_plat_mem_alloc(&host, 0), OK_PLAT_ERR_LIMIT); /* handle cap */
    CHECK_EQ(ok_plat_mem_resize(&host, m2, 25), OK_PLAT_ERR_LIMIT);
    CHECK_EQ(ok_plat_mem_free(&host, m1), OK_PLAT_OK);
    CHECK_EQ(ok_plat_mem_resize(&host, m2, 40), 40);
    CHECK_EQ(ok_plat_mem_free(&host, m2), OK_PLAT_OK);

    /* LIST limits */
    CHECK_EQ(ok_plat_list_new(&host, 4), OK_PLAT_ERR_LIMIT);
    int64_t l1 = ok_plat_list_new(&host, 1);
    int64_t l2 = ok_plat_list_new(&host, 1);
    CHECK(l1 > 0 && l2 > 0);
    CHECK_EQ(ok_plat_list_new(&host, 0), OK_PLAT_ERR_LIMIT);
    CHECK_EQ(ok_plat_list_push(&host, l1, 10), 1);
    CHECK_EQ(ok_plat_list_push(&host, l1, 20), 2);
    CHECK_EQ(ok_plat_list_push(&host, l1, 30), 3);
    CHECK_EQ(ok_plat_list_push(&host, l1, 40), OK_PLAT_ERR_LIMIT); /* single cap */
    CHECK_EQ(ok_plat_list_push(&host, l2, 99), 1);
    CHECK_EQ(ok_plat_list_push(&host, l2, 100), OK_PLAT_ERR_LIMIT); /* total cap = 4 */
    CHECK_EQ(ok_plat_list_pop(&host, l1).status, OK_PLAT_OK);
    CHECK_EQ(ok_plat_list_push(&host, l2, 100), 2); /* reclaimed! */
    CHECK_EQ(ok_plat_list_free(&host, l1), OK_PLAT_OK);
    CHECK_EQ(ok_plat_list_free(&host, l2), OK_PLAT_OK);

    /* FILE limits */
    int64_t f1 = ok_plat_file_create(&host, "f1.bin");
    int64_t f2 = ok_plat_file_create(&host, "f2.bin");
    CHECK(f1 > 0 && f2 > 0);
    CHECK_EQ(ok_plat_file_create(&host, "f3.bin"), OK_PLAT_ERR_LIMIT);
    int64_t buf = ok_plat_mem_alloc(&host, 20);
    CHECK_EQ(ok_plat_file_write(&host, f1, buf, 0, 0, 17), OK_PLAT_ERR_LIMIT);
    CHECK_EQ(ok_plat_file_write(&host, f1, buf, 10, 0, 7), OK_PLAT_ERR_LIMIT);
    CHECK_EQ(ok_plat_file_write(&host, f1, buf, 0, 0, 16), 16);
    CHECK_EQ(ok_plat_file_close(&host, f1), OK_PLAT_OK);
    CHECK_EQ(ok_plat_file_close(&host, f2), OK_PLAT_OK);
    /* Create a 3rd file so directory has 3 entries (> max_dir_entries=2) */
    int64_t f3 = ok_plat_file_create(&host, "f3.bin");
    CHECK(f3 > 0);
    CHECK_EQ(ok_plat_file_close(&host, f3), OK_PLAT_OK);

    /* DIR limits */
    int64_t d1 = ok_plat_dir_open(&host, "");
    int64_t d2 = ok_plat_dir_open(&host, "");
    CHECK(d1 > 0 && d2 > 0);
    CHECK_EQ(ok_plat_dir_open(&host, ""), OK_PLAT_ERR_LIMIT);
    CHECK_EQ(ok_plat_dir_next(&host, d1, buf).status, 1);
    CHECK_EQ(ok_plat_dir_next(&host, d1, buf).status, 1);
    CHECK_EQ(ok_plat_dir_next(&host, d1, buf).status, OK_PLAT_ERR_LIMIT);
    CHECK_EQ(ok_plat_dir_close(&host, d1), OK_PLAT_OK);
    CHECK_EQ(ok_plat_dir_close(&host, d2), OK_PLAT_OK);
    CHECK_EQ(ok_plat_mem_free(&host, buf), OK_PLAT_OK);

    /* Scope depth limit */
    int mark = ok_plat_scope_mark(&host);
    for (int i = 1; i < OK_PLAT_MAX_SCOPES; i++) {
        CHECK_EQ(ok_plat_scope_enter(&host), i);
    }
    CHECK_EQ(ok_plat_scope_enter(&host), OK_PLAT_ERR_LIMIT);
    ok_plat_scope_rewind(&host, mark);
    CHECK_EQ(ok_plat_scope_mark(&host), 0);

    /* Call re-entry guard */
    CHECK_EQ(ok_plat_call_enter(&host), OK_PLAT_OK);
    CHECK_EQ(ok_plat_call_enter(&host), OK_PLAT_ERR_LIMIT);
    ok_plat_call_leave(&host);
    CHECK_EQ(ok_plat_call_enter(&host), OK_PLAT_OK);
    ok_plat_call_leave(&host);

    ok_plat_host_destroy(&host);
}

/* ---------- 7. Traps (div0, overflow, host trap 8) & deterministic cleanup ---------- */

static void test_traps_and_cleanup(const char *base_tmp) {
    char root[PATH_MAX], probe[PATH_MAX];
    make_path(root, sizeof root, base_tmp, "trap_root");
    CHECK_EQ(mkdir(root, 0700), 0);
    make_path(probe, sizeof probe, root, "trap_probe.tmp");

    ok_plat_config cfg = ok_plat_config_default();
    cfg.root_path = root;
    ok_plat_host host;
    CHECK_EQ(ok_plat_host_init(&host, &cfg), OK_PLAT_OK);

    int fds_base = count_open_fds();
    CHECK(fds_base >= 0);

    /* Mode 1: div-by-zero -> status 2 */
    int mark = ok_plat_scope_mark(&host);
    int64_t out = 77777;
    CHECK_EQ(ok_fn_t_trap_after_alloc(ok_plat_as_host(&host), 1, 0, &out), 2);
    CHECK_EQ(out, 77777); /* untouched on trap */
    ok_plat_stats st;
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK(st.live_mem_handles > 0 && st.live_file_handles == 1 && st.live_dir_handles == 1);
    ok_plat_scope_rewind(&host, mark);
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_mem_handles, 0);
    CHECK_EQ(st.live_list_handles, 0);
    CHECK_EQ(st.live_file_handles, 0);
    CHECK_EQ(st.live_dir_handles, 0);
    CHECK_EQ(st.used_mem_bytes, 0);
    CHECK_EQ(st.used_list_items, 0);
    CHECK_EQ(count_open_fds(), fds_base);
    (void)unlink(probe);

    /* Mode 2: Int overflow -> status 1 */
    out = 88888;
    CHECK_EQ(ok_fn_t_trap_after_alloc(ok_plat_as_host(&host), 2, 1, &out), 1);
    CHECK_EQ(out, 88888);
    ok_plat_scope_rewind(&host, mark);
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_mem_handles, 0);
    CHECK_EQ(st.live_file_handles, 0);
    CHECK_EQ(count_open_fds(), fds_base);
    (void)unlink(probe);

    /* Mode 3: Host adapter trap -> status 8 via injected trap */
    /* t_trap_after_alloc does 10 host calls before entering t_inner_trap's loop;
     * inject trap on the very first host call to test immediate unwind too,
     * and also inside t_inner_trap by setting cancel_mode=TRAP after allocs. */
    ok_plat_host_inject_trap(&host, 1);
    out = 99999;
    CHECK_EQ(ok_fn_t_trap_after_alloc(ok_plat_as_host(&host), 3, 0, &out), 8);
    CHECK_EQ(out, 99999);
    ok_plat_scope_rewind(&host, mark);
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK(st.trap_count >= 1);
    CHECK_EQ(st.live_mem_handles, 0);
    CHECK_EQ(count_open_fds(), fds_base);

    /* Destroyed host passed to .ok -> status 8 without crashing */
    ok_host *stale_ctx = ok_plat_as_host(&host);
    ok_plat_host_destroy(&host);
    out = 12345;
    CHECK_EQ(ok_fn_t_scope_escape_check(stale_ctx, &out), 8);
    CHECK_EQ(out, 12345);
}

/* ---------- 8. Cancellation modes (POLL, ERROR, TRAP, external, child) ---------- */

static bool poll_bool(void *user) {
    return *(bool *)user;
}

static void test_cancellation_modes(void) {
    _Atomic int ext_flag = 0;
    ok_plat_config cfg = ok_plat_config_default();
    cfg.external_cancel = &ext_flag;

    ok_plat_host host;
    CHECK_EQ(ok_plat_host_init(&host, &cfg), OK_PLAT_OK);

    demo_domain_ctx dom;
    memset(&dom, 0, sizeof dom);
    ok_plat_bridge_init(&dom.bridge, &host, DEMO_DOMAIN_TAG, &dom);

    /* POLL mode: callback cancels after 3 events -> while exits cleanly at i == 3 */
    ok_plat_host_set_cancel_mode(&host, OK_PLAT_CANCEL_POLL);
    dom.event_count = 0;
    dom.cancel_after = 3;
    int64_t out = -1;
    CHECK_EQ(ok_fn_t_cancel_loop(ok_plat_bridge_as_host(&dom.bridge), 10, false, &out), 0);
    CHECK_EQ(out, 3);

    /* ERROR mode: soft-cancel causes plat_mem_alloc inside loop to return -11 */
    ok_plat_host_clear_cancel(&host);
    ok_plat_host_set_cancel_mode(&host, OK_PLAT_CANCEL_ERROR);
    dom.event_count = 0;
    dom.cancel_after = 2;
    out = -1;
    CHECK_EQ(ok_fn_t_cancel_loop(ok_plat_bridge_as_host(&dom.bridge), 10, true, &out), 0);
    CHECK_EQ(out, OK_PLAT_ERR_CANCELLED);

    /* TRAP mode: hard-cancel causes plat_mem_alloc to return trap 8 */
    ok_plat_host_clear_cancel(&host);
    ok_plat_host_set_cancel_mode(&host, OK_PLAT_CANCEL_TRAP);
    dom.event_count = 0;
    dom.cancel_after = 2;
    out = 55555;
    CHECK_EQ(ok_fn_t_cancel_loop(ok_plat_bridge_as_host(&dom.bridge), 10, true, &out), 8);
    CHECK_EQ(out, 55555);

    /* Parent -> child cancel propagation (both parent->cancelled and external_cancel) */
    ok_plat_host_clear_cancel(&host);
    ok_plat_host child;
    CHECK_EQ(ok_plat_host_init_child(&child, &host, NULL), OK_PLAT_OK);
    CHECK(!ok_plat_is_cancelled(&child));
    ok_plat_host_cancel(&host);
    CHECK(ok_plat_is_cancelled(&child));
    ok_plat_host_clear_cancel(&host);
    CHECK(!ok_plat_is_cancelled(&child));
    atomic_store_explicit(&ext_flag, 1, memory_order_release);
    CHECK(ok_plat_is_cancelled(&host));
    CHECK(ok_plat_is_cancelled(&child));

    /* cancel_poll asks the caller, and soft-cancels effectful operations. */
    bool stop = false;
    ok_plat_config poll_cfg = ok_plat_config_default();
    poll_cfg.cancel_mode = OK_PLAT_CANCEL_ERROR;
    poll_cfg.cancel_poll = poll_bool;
    poll_cfg.cancel_user = &stop;
    ok_plat_host polled;
    CHECK_EQ(ok_plat_host_init(&polled, &poll_cfg), OK_PLAT_OK);
    CHECK(!ok_plat_is_cancelled(&polled));
    CHECK(ok_plat_mem_alloc(&polled, 8) > 0);
    stop = true;
    CHECK(ok_plat_is_cancelled(&polled));
    CHECK_EQ(ok_plat_mem_alloc(&polled, 8), OK_PLAT_ERR_CANCELLED);
    ok_plat_host_destroy(&polled);

    ok_plat_bridge_invalidate(&dom.bridge);
    ok_plat_host_destroy(&child);
    ok_plat_host_destroy(&host);
}

/* ---------- 9. Documented bridge & domain reuse (OkPhotos pattern) ---------- */

static void test_bridge_and_domain_reuse(void) {
    ok_plat_host host;
    CHECK_EQ(ok_plat_host_init(&host, NULL), OK_PLAT_OK);

    demo_domain_ctx dom;
    memset(&dom, 0, sizeof dom);
    ok_plat_bridge_init(&dom.bridge, &host, DEMO_DOMAIN_TAG, &dom);

    uint8_t io_buf[11] = "Hello Ok7!";
    int64_t out = -1;
    CHECK_EQ(ok_fn_t_domain_and_plat(ok_plat_bridge_as_host(&dom.bridge), io_buf, 10, &out), 0);
    CHECK_EQ(out, 1);
    CHECK(memcmp(io_buf, "HELLO OK7!", 10) == 0);
    CHECK_EQ(dom.event_count, 1);
    CHECK_EQ(dom.last_code, 7);
    CHECK_EQ(dom.last_val, 5); /* e,l,l,o,k -> 5 lowercase letters uppercased */

    ok_plat_stats st;
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_mem_handles, 0);

    /* Wrong domain tag traps with status 8 when domain adapter is invoked */
    dom.bridge.domain_tag = UINT64_C(0xDEADBEEF);
    uint8_t io_buf2[4] = "abc";
    out = 44444;
    CHECK_EQ(ok_fn_t_domain_and_plat(ok_plat_bridge_as_host(&dom.bridge), io_buf2, 3, &out), 8);
    CHECK_EQ(out, 44444);
    /* Scope left open due to trap; rewind cleans it deterministically */
    ok_plat_scope_rewind(&host, 0);
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_mem_handles, 0);

    /* Invalidated bridge traps with status 8 */
    ok_plat_bridge_invalidate(&dom.bridge);
    out = 33333;
    CHECK_EQ(ok_fn_t_domain_and_plat((ok_host *)(void *)&dom.bridge, io_buf2, 3, &out), 8);
    CHECK_EQ(out, 33333);

    ok_plat_host_destroy(&host);
}

/* ---------- 10. Multi-module .ok application end-to-end ---------- */

static void test_multi_module_app_e2e(const char *base_tmp) {
    char box[PATH_MAX], root[PATH_MAX], inbox[PATH_MAX], p[PATH_MAX];
    make_path(box, sizeof box, base_tmp, "app_box");
    CHECK_EQ(mkdir(box, 0700), 0);
    make_path(root, sizeof root, box, "root");
    CHECK_EQ(mkdir(root, 0700), 0);
    make_path(inbox, sizeof inbox, root, "inbox");
    CHECK_EQ(mkdir(inbox, 0700), 0);

    /* External file targeted by symlink inside inbox (must be skipped!) */
    make_path(p, sizeof p, box, "secret_outside.dat");
    CHECK(write_host_file(p, "do not read me", 14));

    make_path(p, sizeof p, inbox, "a.dat");
    CHECK(write_host_file(p, "hello world\n", 12));
    make_path(p, sizeof p, inbox, "very_long_sample_filename_exceeding_8_bytes.dat");
    CHECK(write_host_file(p, "OkLang v0.7 Platform 123!\n", 26));
    make_path(p, sizeof p, inbox, "empty.dat");
    CHECK(write_host_file(p, "", 0));
    make_path(p, sizeof p, inbox, ".hidden.dat");
    CHECK(write_host_file(p, "hidden", 6));
    make_path(p, sizeof p, inbox, "notes.txt");
    CHECK(write_host_file(p, "ignore", 6));
    make_path(p, sizeof p, inbox, "subdir");
    CHECK_EQ(mkdir(p, 0700), 0);
    make_path(p, sizeof p, inbox, "evil.dat");
    CHECK_EQ(symlink("../../secret_outside.dat", p), 0);

    ok_plat_config cfg = ok_plat_config_default();
    cfg.root_path = root;
    ok_plat_host host;
    CHECK_EQ(ok_plat_host_init(&host, &cfg), OK_PLAT_OK);

    int fds_before = count_open_fds();

    ok_rec_AppScanSummary summary;
    memset(&summary, 0, sizeof summary);
    CHECK_EQ(ok_fn_app_run_batch(ok_plat_as_host(&host), &summary), 0);
    CHECK_EQ(summary.f_status, 0);
    CHECK(!summary.f_cancelled);
    CHECK_EQ(summary.f_scanned, 7);
    CHECK_EQ(summary.f_matched, 3);
    CHECK_EQ(summary.f_skipped, 4);
    CHECK_EQ(summary.f_total_bytes, 38);
    CHECK(summary.f_digest > 0);

    /* Zero leaks after normal application run */
    ok_plat_stats st;
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_mem_handles, 0);
    CHECK_EQ(st.live_list_handles, 0);
    CHECK_EQ(st.live_file_handles, 0);
    CHECK_EQ(st.live_dir_handles, 0);
    CHECK_EQ(st.used_mem_bytes, 0);
    CHECK_EQ(st.used_list_items, 0);
    CHECK_EQ(count_open_fds(), fds_before);

    /* Verify transformed output files */
    char buf[256];
    size_t len = 0;
    make_path(p, sizeof p, root, "processed/a.dat.out");
    CHECK(read_host_file(p, buf, sizeof buf, &len));
    CHECK_EQ((int64_t)len, 12);
    CHECK(memcmp(buf, "HELLO WORLD\n", 12) == 0);

    make_path(p, sizeof p, root, "processed/very_long_sample_filename_exceeding_8_bytes.dat.out");
    CHECK(read_host_file(p, buf, sizeof buf, &len));
    CHECK_EQ((int64_t)len, 26);
    CHECK(memcmp(buf, "OKLANG V0.7 PLATFORM 123!\n", 26) == 0);

    make_path(p, sizeof p, root, "processed/empty.dat.out");
    CHECK(read_host_file(p, buf, sizeof buf, &len));
    CHECK_EQ((int64_t)len, 0);

    /* Skipped files must NOT have outputs */
    struct stat fst;
    make_path(p, sizeof p, root, "processed/.hidden.dat.out");
    CHECK(lstat(p, &fst) != 0 && errno == ENOENT);
    make_path(p, sizeof p, root, "processed/notes.txt.out");
    CHECK(lstat(p, &fst) != 0 && errno == ENOENT);
    make_path(p, sizeof p, root, "processed/evil.dat.out");
    CHECK(lstat(p, &fst) != 0 && errno == ENOENT);

    /* Verify manifest format and digest */
    make_path(p, sizeof p, root, "processed/manifest.txt");
    CHECK(read_host_file(p, buf, sizeof buf - 1, &len));
    buf[len] = '\0';
    char expected_manifest[256];
    snprintf(expected_manifest, sizeof expected_manifest,
             "files=3\nbytes=38\nmin=0\nmax=26\ndigest=%" PRId64 "\n",
             summary.f_digest);
    CHECK(strcmp(buf, expected_manifest) == 0);

    /* Re-run refuses accidental overwrite with ERR_EXISTS (-6) and leaks nothing */
    ok_rec_AppScanSummary rerun;
    memset(&rerun, 0, sizeof rerun);
    CHECK_EQ(ok_fn_app_run_batch(ok_plat_as_host(&host), &rerun), 0);
    CHECK_EQ(rerun.f_status, OK_PLAT_ERR_EXISTS);
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_mem_handles, 0);
    CHECK_EQ(st.live_list_handles, 0);
    CHECK_EQ(st.live_file_handles, 0);
    CHECK_EQ(st.live_dir_handles, 0);
    CHECK_EQ(count_open_fds(), fds_before);

    /* Pre-cancelled app_main exits with 1 (cancelled) and leaks nothing */
    ok_plat_host_cancel(&host);
    int64_t main_rc = -99;
    CHECK_EQ(ok_fn_app_main(ok_plat_as_host(&host), &main_rc), 0);
    CHECK_EQ(main_rc, 1);
    CHECK_EQ(ok_plat_get_stats(&host, &st), OK_PLAT_OK);
    CHECK_EQ(st.live_mem_handles, 0);
    CHECK_EQ(st.live_file_handles, 0);
    CHECK_EQ(st.live_dir_handles, 0);

    ok_plat_host_destroy(&host);
}

int main(void) {
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || tmpdir[0] == '\0') tmpdir = "/tmp";
    char base_tmp[PATH_MAX];
    int n = snprintf(base_tmp, sizeof base_tmp, "%s/okplat_test_XXXXXX", tmpdir);
    if (n < 0 || (size_t)n >= sizeof base_tmp) {
        fprintf(stderr, "test_platform: TMPDIR path too long\n");
        return 2;
    }
    if (!mkdtemp(base_tmp)) {
        perror("mkdtemp");
        return 2;
    }

    int start_fds = count_open_fds();

    test_mem_functionality();
    test_list_functionality();
    test_file_and_dir_functionality(base_tmp);
    test_path_isolation(base_tmp);
    test_token_scope_generation_cross_host(base_tmp);
    test_limits(base_tmp);
    test_traps_and_cleanup(base_tmp);
    test_cancellation_modes();
    test_bridge_and_domain_reuse();
    test_multi_module_app_e2e(base_tmp);

    int end_fds = count_open_fds();
    if (start_fds >= 0 && end_fds != start_fds) {
        fprintf(stderr, "FAIL: global FD leak detected (start=%d, end=%d)\n", start_fds, end_fds);
        g_failures++;
    }

    rm_tree_path(base_tmp);

    if (g_failures != 0) {
        fprintf(stderr, "test_platform: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("test_platform: all 10 suites passed (open fds: %d -> %d)\n", start_fds, end_fds);
    return 0;
}
