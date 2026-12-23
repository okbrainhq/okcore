/* Calls emitted functions with Bytes, Samples and File parameters. The file
 * system calls of the emitted code go through the wrappers below, which count
 * them and can inject EINTR, errors and short transfers.
 *
 * Usage: systems FILE    (FILE is created, used as scratch data and removed) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <dlfcn.h>
#else
#include <sys/syscall.h>
#endif
#include <unistd.h>
#include "systems_abi.h"

enum { INDEX = 3, NARROW = 4, TRANSFER = 5 };
#define UNSET 777 /* *ok_out before every call; traps must leave it */

static int failures;
static int64_t r;

/* ---------- system calls ---------- */

static int calls;           /* system calls since the last reset */
static int eintr;           /* fail this many calls with EINTR first */
static int fail_errno;      /* then fail with this error, unless 0 */
static int64_t cap = -1;    /* then transfer at most this many bytes, unless -1 */

static bool inject(size_t *count) {
    calls++;
    if (eintr > 0) { eintr--; errno = EINTR; return true; }
    if (fail_errno) { errno = fail_errno; return true; }
    if (count && cap >= 0 && *count > (size_t)cap) *count = (size_t)cap;
    return false;
}

#if defined(__APPLE__)
static ssize_t do_read(int fd, void *p, size_t n, int64_t at) {
    if (inject(&n)) return -1;
    typedef ssize_t (*pread_fn)(int, void *, size_t, off_t);
    pread_fn real_pread = NULL;
    void *sym = dlsym(RTLD_NEXT, "pread");
    if (!sym) { errno = ENOSYS; return -1; }
    memcpy(&real_pread, &sym, sizeof real_pread);
    return real_pread(fd, p, n, (off_t)at);
}
static ssize_t do_write(int fd, const void *p, size_t n, int64_t at) {
    if (inject(&n)) return -1;
    typedef ssize_t (*pwrite_fn)(int, const void *, size_t, off_t);
    pwrite_fn real_pwrite = NULL;
    void *sym = dlsym(RTLD_NEXT, "pwrite");
    if (!sym) { errno = ENOSYS; return -1; }
    memcpy(&real_pwrite, &sym, sizeof real_pwrite);
    return real_pwrite(fd, p, n, (off_t)at);
}

ssize_t pread(int fd, void *p, size_t n, off_t at) { return do_read(fd, p, n, at); }
ssize_t pwrite(int fd, const void *p, size_t n, off_t at) { return do_write(fd, p, n, at); }
int fsync(int fd) {
    if (inject(NULL)) return -1;
    typedef int (*fsync_fn)(int);
    fsync_fn real_fsync = NULL;
    void *sym = dlsym(RTLD_NEXT, "fsync");
    if (!sym) { errno = ENOSYS; return -1; }
    memcpy(&real_fsync, &sym, sizeof real_fsync);
    return real_fsync(fd);
}
#else
static ssize_t do_read(int fd, void *p, size_t n, int64_t at) {
    return inject(&n) ? -1 : syscall(SYS_pread64, fd, p, n, at);
}
static ssize_t do_write(int fd, const void *p, size_t n, int64_t at) {
    return inject(&n) ? -1 : syscall(SYS_pwrite64, fd, p, n, at);
}

/* Which name the emitted call links to depends on the C library. */
ssize_t pread(int fd, void *p, size_t n, off_t at) { return do_read(fd, p, n, at); }
ssize_t pread64(int fd, void *p, size_t n, off64_t at) { return do_read(fd, p, n, at); }
ssize_t pwrite(int fd, const void *p, size_t n, off_t at) { return do_write(fd, p, n, at); }
ssize_t pwrite64(int fd, const void *p, size_t n, off64_t at) { return do_write(fd, p, n, at); }
int fsync(int fd) { return inject(NULL) ? -1 : (int)syscall(SYS_fsync, fd); }
#endif

static void faults(int interrupts, int error, int64_t limit) {
    calls = 0;
    eintr = interrupts;
    fail_errno = error;
    cap = limit;
}

/* ---------- checks ---------- */

static void check(bool good, int line, const char *what) {
    if (good) return;
    failures++;
    fprintf(stderr, "systems_host.c:%d: %s (result %lld, %d calls)\n", line, what, (long long)r, calls);
}
#define CHECK(c) check((c), __LINE__, #c)
/* The call returns OK_OK and the value. */
#define GIVES(value, call) do { r = UNSET; int st = (call); check(st == 0 && r == (value), __LINE__, #call " == " #value); } while (0)
/* The call traps with this status and leaves the result alone. */
#define TRAPS(status, call) do { r = UNSET; int st = (call); check(st == (status) && r == UNSET, __LINE__, #call " traps " #status); } while (0)

static uint32_t seed = 12345;
static uint32_t rnd(void) { return seed = seed * 1664525u + 1013904223u, seed >> 8; }

/* ---------- buffers ---------- */

static void elements(void) {
    /* Exact-size allocations, so that AddressSanitizer sees any stray access. */
    uint8_t *b = malloc(3);
    int16_t *s = malloc(2 * sizeof *s);
    if (!b || !s) abort();
    memcpy(b, "\x00\x80\xff", 3);
    s[0] = INT16_MIN;
    s[1] = INT16_MAX;
#define ELEM(op, i, v) ok_fn_elem(op, b, 3, s, 2, i, v, &r)
    GIVES(3002, ELEM(4, 0, 0)); /* len counts elements, not bytes */
    GIVES(0, ELEM(0, 0, 0));
    GIVES(128, ELEM(0, 1, 0)); /* Bytes are unsigned */
    GIVES(255, ELEM(0, 2, 0));
    GIVES(-32768, ELEM(1, 0, 0));
    GIVES(32767, ELEM(1, 1, 0));
    const int64_t bad[] = { -1, 3, 4, 256, INT64_C(1) << 32, -(INT64_C(1) << 32), INT64_C(1) << 62, INT64_MAX, INT64_MIN };
    for (size_t k = 0; k < sizeof bad / sizeof *bad; k++) {
        TRAPS(INDEX, ELEM(0, bad[k], 0));
        TRAPS(INDEX, ELEM(1, bad[k], 0));
        TRAPS(INDEX, ELEM(2, bad[k], 0));
        TRAPS(INDEX, ELEM(3, bad[k], 0));
    }
    TRAPS(INDEX, ELEM(1, 2, 0));
    TRAPS(INDEX, ELEM(3, 2, 0));

    GIVES(255, ELEM(2, 0, 255)); /* writes return the element read back */
    GIVES(0, ELEM(2, 2, 0));
    GIVES(-32768, ELEM(3, 1, -32768));
    GIVES(32767, ELEM(3, 0, 32767));
    const int64_t wide[] = { -1, 256, 65535, -256, INT64_C(1) << 32, INT64_MAX, INT64_MIN };
    for (size_t k = 0; k < sizeof wide / sizeof *wide; k++) TRAPS(NARROW, ELEM(2, 1, wide[k]));
    const int64_t wide16[] = { -32769, 32768, 65535, 65536, INT64_C(1) << 32, INT64_MAX, INT64_MIN };
    for (size_t k = 0; k < sizeof wide16 / sizeof *wide16; k++) TRAPS(NARROW, ELEM(3, 1, wide16[k]));
    TRAPS(INDEX, ELEM(2, 3, 256)); /* the index is checked first */
    CHECK(b[0] == 255 && b[1] == 128 && b[2] == 0 && s[0] == 32767 && s[1] == -32768);

    /* An empty buffer may be NULL; a wrong negative length never gives access. */
    GIVES(0, ok_fn_elem(4, NULL, 0, NULL, 0, 0, 0, &r));
    TRAPS(INDEX, ok_fn_elem(0, NULL, 0, s, 2, 0, 0, &r));
    TRAPS(INDEX, ok_fn_elem(2, b, -1, s, 2, 0, 1, &r));
    TRAPS(INDEX, ok_fn_elem(1, b, 3, s, INT64_MIN, 0, 0, &r));

    /* op 5 fills Bytes one element too far: a trap keeps the earlier writes. */
    TRAPS(INDEX, ELEM(5, 0, 7));
    CHECK(b[0] == 7 && b[1] == 7 && b[2] == 7);
    free(b);
    free(s);
}

static void kinds(void) {
    uint8_t b[2] = { 1, 0 };
    bool out = false;
    CHECK(ok_fn_kinds(b, 2, "go", true, 0, &out) == 0 && out);
    CHECK(ok_fn_kinds(b, 1, "go", true, 0, &out) == 0 && !out);
    CHECK(ok_fn_kinds(b, 2, "no", true, 0, &out) == 0 && !out);
}

/* ---------- workloads against plain C ---------- */

static int by_value(const void *a, const void *b) { return *(const uint8_t *)a - *(const uint8_t *)b; }

static void workloads(int fd) {
    for (int round = 0; round < 300; round++) {
        const int n = round < 4 ? round : (int)(rnd() % 90);
        uint8_t *b = malloc((size_t)n + 1), *want = malloc((size_t)n + 1);
        int16_t *s = malloc(((size_t)n + 1) * sizeof *s), *swant = malloc(((size_t)n + 1) * sizeof *s);
        if (!b || !want || !s || !swant) abort();
        for (int i = 0; i <= n; i++) {
            b[i] = want[i] = (uint8_t)rnd();
            s[i] = swant[i] = (int16_t)rnd();
        }
        qsort(want, (size_t)n, 1, by_value);
        GIVES(n, ok_fn_sort(b, n, &r));
        CHECK(memcmp(b, want, (size_t)n + 1) == 0);

        const int64_t num = (int64_t)(rnd() % 4001) - 2000, den = 1 + rnd() % 400;
        int64_t clipped = 0;
        for (int i = 0; i < n; i++) {
            int64_t v = swant[i] * num / den;
            if (v > INT16_MAX) { v = INT16_MAX; clipped++; }
            if (v < INT16_MIN) { v = INT16_MIN; clipped++; }
            swant[i] = (int16_t)v;
        }
        GIVES(clipped, ok_fn_gain(s, n, num, den, &r));
        CHECK(memcmp(s, swant, ((size_t)n + 1) * sizeof *s) == 0);

        /* Adds a constant to every byte of a file, one buffer at a time. */
        const int size = (int)(rnd() % 200), by = (int)(rnd() % 256);
        const int64_t chunk = 1 + rnd() % 40;
        uint8_t data[200], got[201], buf[40];
        for (int i = 0; i < size; i++) data[i] = (uint8_t)rnd();
        faults(0, 0, -1);
        CHECK(ftruncate(fd, 0) == 0 && do_write(fd, data, (size_t)size, 0) == size);
        calls = 0;
        GIVES(size, ok_fn_shift(fd, buf, chunk, size, by, &r));
        CHECK(calls == 2 * ((size + chunk - 1) / chunk) + 1); /* and one sync */
        CHECK(do_read(fd, got, sizeof got, 0) == size);
        for (int i = 0; i < size; i++) data[i] = (uint8_t)(data[i] + by);
        CHECK(memcmp(got, data, (size_t)size) == 0);
        if (size > 0) { /* one byte more than the file has */
            GIVES(-1, ok_fn_shift(fd, buf, chunk, size + 1, by, &r));
        }
        free(b);
        free(want);
        free(s);
        free(swant);
    }
    TRAPS(2, ok_fn_gain((int16_t[]){ 1 }, 1, 1, 0, &r));
    TRAPS(1, ok_fn_gain((int16_t[]){ 2 }, 1, INT64_MAX, 1, &r));
}

/* ---------- files ---------- */

enum { READ, WRITE, SYNC };

static void files(const char *path, int fd) {
    uint8_t b[8], keep[8];
#define IO(op, f, offset, count) ok_fn_io(op, f, b, 8, offset, count, &r)
#define FRESH() (memcpy(b, "ABCDEFGH", 8), memcpy(keep, b, 8))
#define KEPT(from) (memcmp(b + (from), keep + (from), 8 - (size_t)(from)) == 0)

    faults(0, 0, -1);
    CHECK(ftruncate(fd, 0) == 0);
    FRESH();
    GIVES(8, IO(WRITE, fd, 0, 8));
    GIVES(3, IO(WRITE, fd, 8, 3)); /* always starts at b[0] */
    CHECK(calls == 2);
    CHECK(lseek(fd, 0, SEEK_END) == 11 && lseek(fd, 5, SEEK_SET) == 5);

    memset(b, 'x', 8);
    memset(keep, 'x', 8);
    calls = 0;
    GIVES(2, IO(READ, fd, 7, 2)); /* H, then the A of the second write */
    CHECK(calls == 1 && b[0] == 'H' && b[1] == 'A' && KEPT(2));
    CHECK(lseek(fd, 0, SEEK_CUR) == 5); /* positional: the file offset does not move */

    /* The end of the file gives a short count, then 0. */
    calls = 0;
    GIVES(3, IO(READ, fd, 8, 8));
    GIVES(0, IO(READ, fd, 11, 8));
    GIVES(0, IO(READ, fd, 1000, 8));
    GIVES(0, IO(READ, fd, 0, 0));
    GIVES(0, IO(WRITE, fd, 0, 0));
    CHECK(calls == 5);
    CHECK(memcmp(b, "ABC", 3) == 0 && KEPT(3));

    /* Bad ranges trap before any system call. */
    FRESH();
    calls = 0;
    const struct { int64_t offset, count; } bad[] = {
        { -1, 1 }, { INT64_MIN, 0 }, { 0, -1 }, { 0, INT64_MIN }, { 0, 9 }, { 0, INT64_MAX },
        { 0, INT64_C(1) << 32 }, { 0, (INT64_C(1) << 32) + 1 }, { -1, -1 }, { INT64_MAX, 9 },
    };
    for (size_t k = 0; k < sizeof bad / sizeof *bad; k++) {
        TRAPS(TRANSFER, IO(READ, fd, bad[k].offset, bad[k].count));
        TRAPS(TRANSFER, IO(WRITE, fd, bad[k].offset, bad[k].count));
    }
    TRAPS(TRANSFER, ok_fn_io(READ, fd, NULL, 0, 0, 1, &r));
    TRAPS(TRANSFER, ok_fn_io(READ, fd, b, -1, 0, 0, &r)); /* a wrong length never helps */
    CHECK(calls == 0 && KEPT(0));
    GIVES(0, ok_fn_io(READ, fd, NULL, 0, 0, 0, &r));

    /* EINTR is retried; nothing else is, and short counts are returned as is. */
    faults(3, 0, -1);
    GIVES(8, IO(READ, fd, 0, 8));
    CHECK(calls == 4);
    faults(2, 0, 3);
    GIVES(3, IO(READ, fd, 0, 8));
    CHECK(calls == 3);
    faults(1, 0, 5);
    GIVES(5, IO(WRITE, fd, 20, 8));
    CHECK(calls == 2 && lseek(fd, 0, SEEK_END) == 25);
    faults(0, 0, 0);
    GIVES(0, IO(WRITE, fd, 0, 8));
    CHECK(calls == 1);
    const int errors[] = { EIO, ENOSPC, EAGAIN };
    for (size_t k = 0; k < sizeof errors / sizeof *errors; k++) {
        faults(1, errors[k], -1);
        GIVES(-1, IO(READ, fd, 0, 8));
        CHECK(calls == 2);
        faults(0, errors[k], -1);
        GIVES(-1, IO(WRITE, fd, 0, 8));
        CHECK(calls == 1);
        faults(2, errors[k], -1);
        GIVES(-1, IO(SYNC, fd, 0, 0));
        CHECK(calls == 3);
    }
    faults(2, 0, -1);
    GIVES(0, IO(SYNC, fd, 0, 0));
    CHECK(calls == 3);

    /* Real errors from the system. */
    faults(0, 0, -1);
    GIVES(-1, IO(READ, -1, 0, 1));
    GIVES(-1, IO(WRITE, -1, 0, 1));
    GIVES(-1, IO(SYNC, -1, 0, 0));
#if defined(__APPLE__)
    GIVES(0, IO(READ, fd, INT64_MAX, 8)); /* Darwin pread past EOF returns 0 */
#else
    GIVES(-1, IO(READ, fd, INT64_MAX, 8)); /* the end of the range overflows */
#endif
    GIVES(-1, IO(WRITE, fd, INT64_MAX, 8));
    const int ro = open(path, O_RDONLY | O_CLOEXEC), wo = open(path, O_WRONLY | O_CLOEXEC);
    int pipes[2];
    CHECK(ro >= 0 && wo >= 0 && pipe(pipes) == 0);
    GIVES(-1, IO(WRITE, ro, 0, 1));
    GIVES(-1, IO(READ, wo, 0, 1));
    GIVES(1, IO(READ, ro, 0, 1));
    GIVES(1, IO(WRITE, wo, 0, 1));
    GIVES(-1, IO(READ, pipes[0], 0, 1)); /* not seekable */
    GIVES(-1, IO(SYNC, pipes[1], 0, 0));
    close(ro);
    close(wo);
    close(pipes[0]);
    close(pipes[1]);

    /* Offsets are 64-bit: a sparse file past 4 GiB. */
    const int64_t far = (INT64_C(5) << 30) + 3;
    FRESH();
    GIVES(4, IO(WRITE, fd, far, 4));
    CHECK(lseek(fd, 0, SEEK_END) == far + 4);
    memset(b, 0, 8);
    GIVES(3, IO(READ, fd, far + 1, 8));
    CHECK(memcmp(b, "BCD", 4) == 0);
    CHECK(ftruncate(fd, 0) == 0);
}

/* ---------- evaluation order ---------- */

static void order(int fd) {
    uint8_t b[2] = { 9, 0 };
#define ORDER(op, i, d) ok_fn_order(op, fd, b, 2, i, d, &r)
    faults(0, 0, -1);
    CHECK(ftruncate(fd, 0) == 0 && do_write(fd, "\x05", 1, 0) == 1);
    GIVES(10, ORDER(0, 0, 0)); /* b[0] is read before read_at replaces it */
    CHECK(b[0] == 5);
    GIVES(6, ORDER(1, 0, 0)); /* and after it when it is on the right */
    TRAPS(2, ORDER(2, 9, 0)); /* the value is computed before the index is checked */
    TRAPS(INDEX, ORDER(2, 9, 1));
    TRAPS(2, ORDER(3, 0, 0)); /* the index is computed before the value */
    GIVES(-1, ORDER(4, 9, 0)); /* and skips the element */
    GIVES(-1, ORDER(4, -1, 0));
    GIVES(1, ORDER(4, 0, 5));
    calls = 0;
    GIVES(0, ORDER(5, 0, 0)); /* the branch with the file call is not selected */
    CHECK(calls == 0);
    GIVES(1, ORDER(5, 0, 1));
    CHECK(calls == 1);
    calls = 0;
    TRAPS(2, ORDER(6, 0, 0)); /* arguments are computed before the call */
    CHECK(calls == 0);
    TRAPS(TRANSFER, ORDER(7, 0, 0)); /* the write before it stays */
    CHECK(b[1] == 42);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const int fd = open(argv[1], O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        perror(argv[1]);
        return 2;
    }
    elements();
    kinds();
    workloads(fd);
    files(argv[1], fd);
    order(fd);
    close(fd);
    unlink(argv[1]);
    if (failures) return 1;
    puts("systems ok");
    return 0;
}
