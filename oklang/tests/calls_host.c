/* Calls the emitted functions of trail.ok, tones.ok and exif.ok (see run.sh)
 * directly, the first and the last one of a file alike. twin_* is tones.ok with
 * every loop preflight made to fail: both must do the same, write by write.
 * argv[1] is a scratch file. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "systems_abi.h"

int ok_twin_tones(int64_t op, uint8_t *s, int64_t s_len, uint8_t *d, int64_t d_len, int64_t count, int64_t white,
                  int64_t lift, int64_t *ok_out);

static int failures;
#define CHECK(x) ((x) ? (void)0 : (failures++, (void)fprintf(stderr, "calls_host.c:%d: %s\n", __LINE__, #x)))

/* trail(op, log, d): the status, the result (-7: untouched) and which ids were
 * logged, in order. log[0] is how many. */
static void trail(int line, int64_t op, int64_t d, int status, int64_t result, const char *ids) {
    uint8_t log[8] = { 0 }, want[8] = { 0 };
    int64_t r = -7;
    want[0] = (uint8_t)strlen(ids);
    for (size_t i = 0; ids[i]; i++) want[i + 1] = (uint8_t)(ids[i] - '0');
    const int got = ok_fn_trail(op, log, 8, d, &r);
    if (got == status && r == result && memcmp(log, want, 8) == 0) return;
    failures++;
    fprintf(stderr, "calls_host.c:%d: trail %d: status %d, result %lld, log %d: %d %d %d %d\n", line, (int)op, got,
            (long long)r, log[0], log[1], log[2], log[3], log[4]);
}
#define TRAIL(...) trail(__LINE__, __VA_ARGS__)

static void order(void) {
    TRAIL(0, 0, 0, 7, "123");            /* operands: left to right, once each */
    TRAIL(1, 0, 0, 0, "566");            /* index, value, then the store, here of a third 6 */
    TRAIL(2, 0, 0, 1 + 3 + 5 + 7, "192"); /* start, end, step: once, before the loop */
    TRAIL(3, 1, 0, 1, "1");              /* or */
    TRAIL(3, 0, 0, 1, "02");
    TRAIL(4, 1, 0, 1, "12");             /* and */
    TRAIL(4, 0, 0, 0, "0");
    TRAIL(5, 1, 0, 2, "12");             /* one branch */
    TRAIL(5, 0, 0, 3, "03");
    TRAIL(6, 0, 0, 41, "4");             /* an element is read when its turn comes */
    TRAIL(7, 0, 0, 14, "4");             /* a 'let' keeps the old value */
    TRAIL(8, 0, 0, 5, "345");            /* the inner call first */
    TRAIL(9, 0, 4, -7, "10");            /* the second call stops halfway: it has counted, but not logged */
    TRAIL(10, 0, 2, -7, "12");           /* a later argument stops: neither the rest nor the call */
    TRAIL(10, 1, 0, 1231, "123");
    TRAIL(11, 1, 0, 42, "42");           /* the same buffer for both parameters */
}

/* Buffers of exactly the given lengths, so that AddressSanitizer sees every wrong access. */
static void tones(void) {
    unsigned seed = 1;
    long fine = 0, stopped = 0;
    for (long n = 0; n < 60000; n++) {
        int64_t v[7];
        for (int i = 0; i < 7; i++) {
            seed = seed * 1103515245u + 12345u;
            v[i] = (seed >> 16) % 48;
        }
        const int64_t op = v[0] % 6, s_len = v[1], d_len = v[2] < 24 ? s_len : v[2];
        const int64_t count = v[3] < 40 ? (op < 2 ? s_len / 3 : s_len) + (v[3] < 30 ? 0 : v[3] - 35) : v[3] == 40 ? INT64_MAX : 0;
        const int64_t white = v[4] < 2 ? 0 : v[4] < 24 ? 255 : v[4] * 5, lift = v[5] < 40 ? v[5] - 20 : v[5] == 47 ? INT64_MAX : v[5] * 9;
        uint8_t *m[4];
        for (int i = 0; i < 4; i++) {
            m[i] = malloc((size_t)(i % 2 ? d_len : s_len));
            for (int64_t k = 0; k < (i % 2 ? d_len : s_len); k++) m[i][k] = (uint8_t)((k * 37 + v[6]) % (v[6] < 20 ? 24 : 256));
        }
        int64_t r = -7, q = -7;
        const int status = ok_fn_tones(op, m[0], s_len, m[1], d_len, count, white, lift, &r);
        const int twin = ok_twin_tones(op, m[2], s_len, m[3], d_len, count, white, lift, &q);
        CHECK(status == twin && r == q && (status == 0) == (r != -7));
        CHECK(s_len == 0 || memcmp(m[0], m[2], (size_t)s_len) == 0);
        CHECK(d_len == 0 || memcmp(m[1], m[3], (size_t)d_len) == 0);
        if (status) stopped++; else fine++;
        for (int i = 0; i < 4; i++) free(m[i]);
        if (failures > 9) return;
    }
    CHECK(fine > 10000 && stopped > 10000);

    /* What a helper returns or writes is checked where it is used, in the fast copy too. */
    uint8_t s[12], d[12];
    int64_t r = -7;
    memset(s, 100, 12);
    s[5] = 250;
    memset(d, 7, 12);
    CHECK(ok_fn_tones(2, s, 12, d, 12, 12, 255, 10, &r) == 4 && r == -7); /* 260 does not fit; no clamp */
    CHECK(d[4] == 110 && d[5] == 7 && d[6] == 7);
    memset(s, 3, 12);
    s[4] = 12;
    memset(d, 0, 12);
    CHECK(ok_fn_tones(3, s, 12, d, 12, 12, 255, 0, &r) == 3 && r == -7); /* the index comes from a helper */
    CHECK(d[3] == 4);
    CHECK(ok_fn_tones(4, s, 12, d, 12, 12, 200, 0, &r) == 3 && r == -7); /* a helper writes the index */
    CHECK(s[0] == 200 && s[1] == 3);
    CHECK(ok_fn_level(200, 100, 5, true, &r) == 0 && r == 255);          /* a helper has the same interface */
    r = -7;
    CHECK(ok_fn_level(200, 0, 5, true, &r) == 2 && r == -7);
    CHECK(ok_fn_level(INT64_MAX, 1, 5, true, &r) == 1 && r == -7);
}

/* A made-up TIFF directory of 3 entries, in both byte orders. */
static int64_t exif(int fd, bool big, int64_t offset, int64_t scratch, int *status) {
    uint8_t f[80] = { 0 }, *b = malloc((size_t)scratch);
    int64_t r = -7;
    memcpy(f, big ? "MM\0*" : "II*\0", 4);
    f[big ? 7 : 4] = (uint8_t)offset;
    f[big ? offset + 1 : offset] = 3;
    static const int tags[3] = { 0x010F, 0x0112, 0x011A };
    for (int i = 0; i < 3; i++) {
        uint8_t *e = f + offset + 2 + 12 * i;
        e[big ? 0 : 1] = (uint8_t)(tags[i] >> 8);
        e[big ? 1 : 0] = (uint8_t)tags[i];
        e[big ? 3 : 2] = 3;
        e[big ? 7 : 4] = 1;
        e[big ? 9 : 8] = (uint8_t)(5 + i);
    }
    if (pwrite(fd, f, sizeof f, 0) != (ssize_t)sizeof f) return -100;
    *status = ok_fn_orientation(fd, b, scratch, &r);
    free(b);
    return r;
}

static void files(const char *path) {
    int status = -1;
    int64_t r = -7;
    uint8_t b[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    bool full = true;
    const int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0);
    CHECK(exif(fd, false, 8, 80, &status) == 6 && status == 0);
    CHECK(exif(fd, true, 8, 80, &status) == 6 && status == 0);
    CHECK(exif(fd, true, 26, 80, &status) == 6 && status == 0);
    CHECK(exif(fd, true, 8, 7, &status) == -7 && status == 5);   /* read_at in a helper stops everything */
    CHECK(exif(fd, false, 8, 11, &status) == -7 && status == 5);
    CHECK(ok_fn_load(fd, b, 8, 76, 8, &full) == 0 && !full);     /* a short read is no error */
    CHECK(ok_fn_load(-1, b, 8, 0, 8, &full) == 0 && !full);
    b[0] = 0x12; b[1] = 0x34; b[2] = 0x56; b[3] = 0x78;
    CHECK(ok_fn_u16(b, 8, 0, true, &r) == 0 && r == 0x1234);
    CHECK(ok_fn_u32(b, 8, 0, true, &r) == 0 && r == 0x12345678);
    CHECK(ok_fn_u32(b, 8, 0, false, &r) == 0 && r == 0x78563412);
    r = -7;
    CHECK(ok_fn_u32(b, 8, 5, false, &r) == 3 && r == -7);        /* from the second u16 in it */
    CHECK(ok_fn_u32(b, 8, INT64_MAX, false, &r) != 0 && r == -7);
    CHECK(close(fd) == 0 && unlink(path) == 0);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    order();
    tones();
    files(argv[1]);
    if (failures) return 1;
    puts("calls ok");
    return 0;
}
