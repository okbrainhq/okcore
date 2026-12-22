/* Loops with a preflight (the program "reach" in run.sh): valid and invalid
 * index ranges, what is written before an error, overlapping buffers, and the
 * same calls to a twin whose fast copies never run. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "systems_abi.h"

int ok_fn_twin(int64_t op, uint8_t *d, int64_t d_len, uint8_t *s, int64_t s_len, int64_t from, int64_t to, int64_t by,
               int64_t scale, int64_t off, int64_t *ok_out);

enum { OVERFLOW = 1, DIV_ZERO = 2, INDEX = 3, NARROW = 4, STEP = 6, CLAMP = 7 };
#define UNSET 777 /* *ok_out before every call; an error must leave it */

static int failures;

static void check(bool good, int line, const char *what) {
    if (good) return;
    if (++failures <= 20) fprintf(stderr, "loops_host.c:%d: %s\n", line, what);
}

/* ---------- known results ---------- */

/* Calls both functions with d = 0, 0, ... and s = 1, 2, 3, ..., each in an
 * allocation of exactly that size, so that AddressSanitizer sees any stray
 * access. want is d afterwards, as one digit for each element. */
static void known(int line, int64_t op, int d_len, int s_len, int64_t from, int64_t to, int64_t by, int64_t scale,
                  int64_t off, int status, int64_t result, const char *want) {
    for (int twin = 0; twin < 2; twin++) {
        uint8_t *d = calloc((size_t)d_len + !d_len, 1), *s = malloc((size_t)s_len + !s_len);
        char got[64] = "";
        int64_t r = UNSET;
        if (!d || !s) abort();
        for (int i = 0; i < s_len; i++) s[i] = (uint8_t)(i + 1);
        const int st = (twin ? ok_fn_twin : ok_fn_reach)(op, d, d_len, s, s_len, from, to, by, scale, off, &r);
        for (int i = 0; i < d_len; i++) got[i] = (char)('0' + d[i]);
        for (int i = 0; i < s_len; i++) check(s[i] == i + 1, line, "source changed");
        check(st == status, line, twin ? "status of the twin" : "status");
        check(r == (status ? UNSET : result), line, twin ? "result of the twin" : "result");
        check(strcmp(got, want) == 0, line, twin ? "bytes of the twin" : "bytes");
        free(d);
        free(s);
    }
}
#define GIVES(result, want, ...) known(__LINE__, __VA_ARGS__, 0, result, want)
#define TRAPS(status, want, ...) known(__LINE__, __VA_ARGS__, status, 0, want)

static void bounds(void) {
    const int64_t max = INT64_MAX, min = INT64_MIN, e61 = INT64_C(1) << 61;
    /* d[i * scale + off] = s[i];  op, len(d), len(s), from, to, by, scale, off */
    GIVES(6, "123456", 0, 6, 6, 0, 6, 1, 1, 0);
    GIVES(2, "100400", 0, 6, 6, 0, 6, 3, 1, 0);
    GIVES(2, "1004", 0, 4, 4, 0, 6, 3, 1, 0); /* the end is outside, the last index is not */
    GIVES(4, "1002003004", 0, 10, 4, 0, 4, 1, 3, 0);
    TRAPS(INDEX, "100200300", 0, 9, 4, 0, 4, 1, 3, 0);
    TRAPS(INDEX, "1234", 0, 4, 5, 0, 5, 1, 1, 0); /* what was written before the error stays */
    TRAPS(INDEX, "12300", 0, 5, 3, 0, 5, 1, 1, 0);
    TRAPS(INDEX, "0000", 0, 4, 4, -1, 4, 1, 1, 0);
    TRAPS(INDEX, "1234", 0, 4, 4, 0, max, 1, 1, 0);
    TRAPS(INDEX, "0000", 0, 4, 4, max - 5, max, 3, 1, 0);
    GIVES(4, "4321", 0, 4, 4, 0, 4, 1, -1, 3); /* backwards */
    TRAPS(INDEX, "3210", 0, 4, 4, 0, 4, 1, -1, 2);
    GIVES(4, "0040", 0, 4, 4, 0, 4, 1, 0, 2);
    TRAPS(INDEX, "1000", 0, 4, 4, 0, 3, 1, 2 * e61, 0);
    TRAPS(OVERFLOW, "0000", 0, 4, 4, 2, 4, 1, 2 * e61, 0);
    TRAPS(INDEX, "0000", 0, 4, 4, 0, 4, 1, 1, max);
    TRAPS(OVERFLOW, "0000", 0, 4, 4, 1, 4, 1, 1, max);
    GIVES(1, "1000", 0, 4, 4, 0, 4, max, 1, 0);
    TRAPS(STEP, "0000", 0, 4, 4, 0, 4, 0, 1, 0);
    TRAPS(STEP, "0000", 0, 4, 4, 4, 0, -1, 1, 0);
    TRAPS(STEP, "0000", 0, 4, 4, 0, 4, min, 1, 0);
    GIVES(0, "0000", 0, 4, 4, 4, 4, 1, 1, 0);
    GIVES(0, "", 0, 0, 0, 0, min, 1, 1, 0);
    TRAPS(INDEX, "", 0, 0, 0, 0, 1, 1, 1, 0);

    /* d[i] = s[i * scale + off]; */
    GIVES(4, "01234", 1, 5, 4, 1, 5, 0, 1, -1);
    TRAPS(INDEX, "00000", 1, 5, 4, 0, 5, 0, 1, -1);
    TRAPS(INDEX, "23450", 1, 5, 5, 0, 5, 0, 1, 1);
    GIVES(3, "135", 1, 3, 5, 0, 3, 0, 2, 0);
    TRAPS(INDEX, "130", 1, 3, 4, 0, 3, 0, 2, 0);
    TRAPS(INDEX, "100", 1, 3, 4, 0, 2, 0, e61, 0);
    TRAPS(OVERFLOW, "00000", 1, 5, 4, 4, 5, 0, e61, 0);
    TRAPS(INDEX, "100", 1, 3, 4, 0, 2, 0, min, 0);
    TRAPS(OVERFLOW, "000", 1, 3, 4, -1, 2, 0, min, 0);

    /* A nest: y in 0..to step 2, x in y..from step by, index y * scale + x, second source off away. */
    GIVES(6, "2345000000<=", 3, 12, 13, 4, 4, 1, 4, 1);
    TRAPS(INDEX, "2345000000<0", 3, 12, 12, 4, 4, 1, 4, 1);
    TRAPS(INDEX, "2345000000<", 3, 11, 13, 4, 4, 1, 4, 1);
    GIVES(3, "2040000000<0", 3, 12, 12, 4, 4, 2, 4, 1);
    TRAPS(INDEX, "000000000000", 3, 12, 13, 4, 4, 1, 4, -1);
    TRAPS(STEP, "000000000000", 3, 12, 13, 4, 4, 0, 4, 1);
    GIVES(0, "000000000000", 3, 12, 13, 4, 0, 0, 4, 1); /* the inner loop is not reached */
    GIVES(0, "00", 3, 2, 2, 0, 6, 1, max, max);       /* and here never runs */
    TRAPS(INDEX, "00", 3, 2, 4, 4, 6, 1, 0, max);
    TRAPS(OVERFLOW, "234", 3, 3, 4, 3, 4, 1, max, 1); /* in the second row */

    /* Indexes that stay checked in the fast copy: d[i] = d[s[i]]; and d[n] = s[i]; n = n + by; */
    GIVES(3, "0000", 4, 4, 3, 0, 3, 0, 0, 0);
    TRAPS(INDEX, "0000", 4, 4, 4, 0, 4, 0, 0, 0);
    GIVES(6, "10203", 5, 5, 5, 0, 3, 2, 0, 0);
    TRAPS(INDEX, "10203", 5, 5, 5, 0, 4, 2, 0, 0);
    TRAPS(INDEX, "10000", 5, 5, 5, 0, 4, -1, 0, 0);

    /* Values that are invalid after some writes: d[i] = s[i] * scale + off; */
    GIVES(3, "246", 6, 3, 3, 0, 3, 0, 2, 0);
    TRAPS(NARROW, "2100", 6, 4, 4, 0, 4, 0, -1, 3);
    TRAPS(OVERFLOW, "500", 6, 3, 3, 0, 3, 0, max, -max + 5);
    TRAPS(NARROW, "000", 6, 3, 3, 0, 3, 0, max, 0);

    /* Leaving early, before an index that is invalid. */
    GIVES(2, "", 7, 0, 5, 0, 100, 1, 3, 0);
    TRAPS(INDEX, "", 7, 0, 5, 0, 100, 1, 9, 0);
    GIVES(-1, "", 7, 0, 5, 0, 5, 1, 9, 0);
    GIVES(-1, "", 7, 0, 5, 0, 6, 2, 4, 0);

    /* d[clamp(i + off, 0, len(d) - 1)] = s[i % len(s)]; */
    GIVES(6, "1233", 8, 4, 3, 0, 6, 0, 0, 0);
    GIVES(6, "3123", 8, 4, 3, 0, 6, 0, 0, -2);
    TRAPS(DIV_ZERO, "0000", 8, 4, 0, 0, 6, 0, 0, 0);
    TRAPS(CLAMP, "", 8, 0, 3, 0, 6, 0, 0, 0);
    TRAPS(INDEX, "0000", 8, 4, 3, -1, 6, 0, 0, 0);
    TRAPS(OVERFLOW, "0001", 8, 4, 3, 0, 6, 0, 0, max);

    GIVES(0, "0000000000", 9, 10, 0, 0, 0, 0, 0, 0);
    TRAPS(INDEX, "000000000", 9, 9, 0, 0, 0, 0, 0, 0);
    GIVES(2, "001234", 10, 6, 4, 0, 4, 0, 0, 2); /* d[i + n] with a var n that the loop leaves alone */
    TRAPS(INDEX, "000123", 10, 6, 4, 0, 4, 0, 0, 3);
}

/* A wrong negative length never gives access, and an empty buffer may be NULL. */
static void lengths(void) {
    uint8_t d[4] = { 0 }, s[4] = { 1, 2, 3, 4 };
    int64_t r = UNSET;
    for (int64_t op = 0; op <= 2; op++) {
        check(ok_fn_reach(op, d, -1, s, 4, 0, 4, 1, 1, 0, &r) == INDEX && r == UNSET, __LINE__, "negative length of d");
        check(ok_fn_reach(op, d, 4, s, INT64_MIN, 0, 4, 1, 1, 0, &r) != 0 && r == UNSET, __LINE__, "negative length of s");
        check(ok_fn_reach(op, NULL, 0, NULL, 0, 0, 1, 1, 1, 0, &r) != 0 && r == UNSET, __LINE__, "NULL");
        check(ok_fn_reach(op, NULL, 0, NULL, 0, 0, 0, 1, 1, 0, &r) == 0 && r == 0, __LINE__, "empty NULL");
        r = UNSET;
    }
    check(memcmp(d, "\0\0\0\0", 4) == 0, __LINE__, "written");
}

/* ---------- overlapping buffers ---------- */

/* Each element is read after the ones before it have been written, however the
 * C compiler combines them. */
static void overlaps(void) {
    for (int shift = -40; shift <= 40; shift++) {
        uint8_t got[200], want[200];
        int64_t r = 0;
        for (int i = 0; i < 200; i++) got[i] = want[i] = (uint8_t)(i * 37 + 11);
        volatile uint8_t *d = want + 50, *s = want + 50 + shift;
        for (int i = 0; i < 100; i++) d[i] = s[i];
        check(ok_fn_reach(1, got + 50, 100, got + 50 + shift, 100, 0, 100, 0, 1, 0, &r) == 0 && r == 100, __LINE__, "status");
        check(memcmp(got, want, 200) == 0, __LINE__, "d[i] = s[i] with an overlap");
        for (int i = 0; i < 100; i++) d[i] = (uint8_t)(d[i] + s[99 - i] > 255 ? 255 : d[i] + s[99 - i]);
        check(ok_fn_reach(2, got + 50, 100, got + 50 + shift, 100, 0, 100, 1, 0, 0, &r) == 0 && r == 100, __LINE__, "status");
        check(memcmp(got, want, 200) == 0, __LINE__, "d[i] = min(d[i] + s[99 - i], 255) with an overlap");
    }
}

/* ---------- against the twin ---------- */

static uint64_t state = 1;
static uint64_t rnd(void) { /* splitmix64 */
    uint64_t z = state += UINT64_C(0x9E3779B97F4A7C15);
    z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
    return z ^ (z >> 31);
}
static int64_t in(int64_t lo, int64_t hi) { return lo + (int64_t)(rnd() % (uint64_t)(hi - lo + 1)); }

static int64_t number(int64_t lo, int64_t hi, bool edges) {
    static const int64_t edge[] = { INT64_MAX, INT64_MAX - 1, INT64_MIN, INT64_MIN + 1, INT64_C(1) << 62, INT64_C(1) << 61,
                                    INT64_C(1) << 32, INT64_C(3037000500), -(INT64_C(1) << 32), INT32_MAX, INT32_MIN };
    return edges && in(0, 19) == 0 ? edge[rnd() % (sizeof edge / sizeof *edge)] : in(lo, hi);
}

static void compare(void) {
    enum { SIZE = 96 };
    for (int round = 0; round < 200000; round++) {
        uint8_t a[SIZE], b[SIZE];
        for (int i = 0; i < SIZE; i++) a[i] = b[i] = (uint8_t)in(0, round % 3 ? 40 : 255);
        const int64_t op = in(0, 10), d = in(0, SIZE), s = in(0, SIZE), dn = in(0, SIZE - d), sn = in(0, SIZE - s);
        const int64_t shorter = dn < sn ? dn : sn;
        const bool edges = op != 3 && op != 8; /* those two would not end */
        const int64_t from = in(0, 2) ? 0 : number(-2, 20, edges);
        const int64_t to = in(0, 1) ? shorter : number(-2, SIZE, edges);
        const int64_t by = number(op == 5 || in(0, 9) == 0 ? -1 : 1, 5, true);
        const int64_t scale = in(0, 1) ? 1 : number(-2, 6, true), off = in(0, 1) ? 0 : number(-3, 40, true);
        int64_t ra = UNSET, rb = UNSET;
        const int sa = ok_fn_reach(op, a + d, dn, a + s, sn, from, to, by, scale, off, &ra);
        const int sb = ok_fn_twin(op, b + d, dn, b + s, sn, from, to, by, scale, off, &rb);
        if (sa == sb && ra == rb && memcmp(a, b, SIZE) == 0) continue;
        check(false, __LINE__, "the twin differs");
        fprintf(stderr, "  round %d: op %d status %d, %d\n", round, (int)op, sa, sb);
        return;
    }
}

int main(void) {
    bounds();
    lengths();
    overlaps();
    compare();
    if (failures) return 1;
    puts("loops ok");
    return 0;
}
