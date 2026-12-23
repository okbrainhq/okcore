/* Calls buffers.ok. Each line of the output says how many results were compared with those of the same loop
 * in C, and how many have other bits. With an argument, measures two of the loops instead. Compile this file
 * with -ffp-contract=off. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L /* clock_gettime */
#endif
#include "buffers.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { N = 4096, TAPS = 32, PHASES = 16 };
static float in[N], other[N], got[N], want[N];
static int32_t ints[N], want_ints[N];
static int16_t pcm[2 * N];
static uint64_t seed = 88172645463325252u;
static int failed;

static uint32_t bits(float x) { uint32_t u; memcpy(&u, &x, sizeof u); return u; }
static float from_bits(uint32_t u) { float x; memcpy(&x, &u, sizeof x); return x; }

static uint32_t next(void) {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return (uint32_t)(seed >> 16);
}

static float audio(void) { return (float)((double)(int32_t)next() * 0x1p-31); } /* -1 to 1 */
static float moderate(void) { return audio() * (float)(1 << next() % 12); }
static float any(void) { return from_bits(next()); } /* also infinite, subnormal and NaN */
static float (*const kinds[])(void) = { audio, moderate, any };

static void numbers(float *x, float (*number)(void)) {
    for (int i = 0; i < N; i++) x[i] = number();
}

static int differ32(const float *a, const float *b, int n) { /* a NaN can be any NaN */
    int bad = 0;
    for (int i = 0; i < n; i++) bad += a[i] != a[i] ? b[i] == b[i] : bits(a[i]) != bits(b[i]);
    return bad;
}

static void report(const char *name, int values, int differ) {
    printf("%s: %d values, %d differ\n", name, values, differ);
    if (differ) failed = 1;
}

static void must(int status) {
    if (status != 0) { printf("status %d\n", status); exit(1); }
}

static void check(int ok, const char *what) {
    if (!ok) { printf("wrong: %s\n", what); failed = 1; }
}

/* ---------- the interface */

struct seen { const uint8_t *b; float *x; const uint64_t *q; int64_t nb, nx, nq; };
struct context { struct seen seen[8]; int calls, changes; };

int ok_host_kb_see(ok_host *ctx, const uint8_t *b, int64_t nb, float *x, int64_t nx, const uint64_t *q, int64_t nq, int64_t *ok_out) {
    struct context *c = (struct context *)(void *)ctx;
    c->seen[c->calls++] = (struct seen){ b, x, q, nb, nx, nq };
    *ok_out = 0;
    return 0;
}

int ok_host_kb_change(ok_host *ctx, int32_t *w, int64_t n) {
    struct context *c = (struct context *)(void *)ctx;
    for (int64_t i = 0; i < n; i++) w[i] = w[i] * 2 + 1;
    c->changes += (int)n;
    return 0;
}

static void interface(void) {
    int (*const types)(uint8_t *, int64_t, int8_t *, int64_t, uint16_t *, int64_t, int16_t *, int64_t, uint32_t *, int64_t, int32_t *, int64_t, uint64_t *, int64_t,
                       int64_t *, int64_t, float *, int64_t, double *, int64_t, int64_t *) = ok_fn_kb_types;
    int (*const constant)(const uint8_t *, int64_t, const int8_t *, int64_t, const uint16_t *, int64_t, const int16_t *, int64_t, const uint32_t *, int64_t, const int32_t *, int64_t,
                          const uint64_t *, int64_t, const int64_t *, int64_t, const float *, int64_t, const double *, int64_t, uint8_t *, int64_t, int16_t *, int64_t) = ok_fn_kb_const;
    int64_t out = 0;
    must(types(NULL, 1, NULL, 2, NULL, 3, NULL, 4, NULL, 5, NULL, 6, NULL, 7, NULL, 8, NULL, 9, NULL, 10, &out)); /* only the lengths are used */
    check(out == 55, "lengths");
    must(constant(NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0));

    uint8_t b[8];
    float x[8];
    uint64_t q[8];
    for (int from = 0; from <= 8; from++)
        for (int to = from; to <= 8; to++) {
            struct context c = { 0 };
            must(ok_fn_kb_views((ok_host *)(void *)&c, b, 8, x, 8, q, 8, from, to, &out));
            const struct seen *s = c.seen;
            check(c.calls == 5 && c.changes == 5 && out == 100 + 23 * 10 + 3, "calls of the host");
            check(s[0].b == b && s[0].x == x && s[0].q == q && s[0].nb == 8 && s[0].nx == 8 && s[0].nq == 8, "whole buffers");
            check(s[1].b == b + from && s[1].x == x + from && s[1].q == q + from && s[1].nb == to - from && s[1].nx == to - from && s[1].nq == to - from, "slices");
            check(s[2].b == b && s[2].nb == from && s[2].x == x + to && s[2].nx == 8 - to && s[2].q == q + 2 && s[2].nq == 0, "slices at the ends");
            check(s[3].nb == 4 && memcmp(s[3].b, "text", 4) == 0 && s[4].nb == 16 && memcmp(s[4].b, "0123456789abcdef", 16) == 0, "a text and a table");
        }
    FILE *file = tmpfile();
    uint8_t text[25] = "0123456789abcdefghijklmn", back[20];
    check(file && fwrite(text, 1, 24, file) == 24 && fflush(file) == 0, "a file");
    memset(back, 7, sizeof back);
    must(ok_fn_kb_file(fileno(file), back, 20, 2, 18, &out));
    for (int i = 6; i < 14; i++) text[i] ^= 0xFF; /* 4 to 12 of the block that starts at 2 */
    check(out == 18 && back[0] == 7 && back[1] == 7 && memcmp(back + 2, text + 2, 18) == 0, "a file through an array and slices");
    check(ok_fn_kb_file(fileno(file), back, 20, 2, 19, &out) == 5, "more than the slice has room for");
    fclose(file);
    for (int64_t n = -2; n < 6; n++) check(ok_fn_kb_short(text, n, &out) == (n < 0 ? 3 : 0) && (n < 0 || out == (n < 3 ? n : 3)), "a length that cannot be");

    /* An empty buffer can be NULL, and stays that. The slice q[2..2] of it is an error. */
    struct context c = { 0 };
    check(ok_fn_kb_views((ok_host *)(void *)&c, NULL, 0, NULL, 0, NULL, 0, 0, 0, &out) == 3 && c.calls == 2, "slices of nothing");
    for (int i = 0; i < 2; i++) check(!c.seen[i].b && !c.seen[i].x && !c.seen[i].q && c.seen[i].nb + c.seen[i].nx + c.seen[i].nq == 0, "NULL");
}

/* ---------- the loops in C */

/* These two as in a mixer that is written for speed: the C compiler may assume that nothing overlaps. */
static void ramp(float *restrict d, const float *restrict s, float start, float step, int32_t k, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) d[i] += s[i] * (start + step * (float)(k + (int32_t)i));
}

static void gain(float *restrict d, const float *restrict s, float g, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) d[i] += s[i] * g;
}

static int32_t to_s24(float f) {
    const float v = f * 8388608.0f;
    if (!(v > -8388608.0f)) return -8388608; /* also a NaN */
    if (v > 8388607.0f) return 8388607;
    return (int32_t)lrintf(v);
}

static int resample(float *d, int n, const float *x, int frames, float bank[][TAPS], double ratio) {
    double at = 0.0;
    int i = 0;
    for (; i < n; i++, at += ratio) {
        const int k = (int)at;
        if (k + TAPS > frames) break;
        const double phase = (at - k) * PHASES;
        const int row = (int)phase < PHASES - 1 ? (int)phase : PHASES - 1;
        const float t = (float)(phase - row);
        float h[TAPS], sum = 0.0f;
        for (int j = 0; j < TAPS; j++) h[j] = bank[row][j] + (bank[row + 1][j] - bank[row][j]) * t;
        for (int j = 0; j < TAPS; j++) sum += x[k + j] * h[j];
        d[i] = sum;
    }
    return i;
}

/* ---------- time */

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static int larger(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* The median time of a call, of each loop in turn. The pointers are volatile, so nothing is inlined. */
static void measure(void) {
    enum { ROUNDS = 301, CALLS = 400 };
    static const char *const names[] = { "ramp", "gain" };
    static double t[4][ROUNDS];
    void (*volatile c_ramp)(float *restrict, const float *restrict, float, float, int32_t, uint32_t) = ramp;
    int (*volatile ok_ramp)(float *, int64_t, const float *, int64_t, float, float, int64_t, int64_t) = ok_fn_kb_ramp;
    void (*volatile c_gain)(float *restrict, const float *restrict, float, uint32_t) = gain;
    int (*volatile ok_gain)(float *, int64_t, const float *, int64_t, float, int64_t) = ok_fn_kb_gain;
    numbers(in, audio);
    for (int n = 256; n <= N; n *= 16) {
        for (int r = 0; r < ROUNDS; r++)
            for (int j = 0; j < 4; j++) {
                const int which = (r + j) % 4;
                memset(got, 0, sizeof got);
                const double start = now();
                for (int i = 0; i < CALLS; i++) {
                    if (which == 0) c_ramp(got, in, 0.25f, 1e-5f, 100, (uint32_t)n);
                    else if (which == 1) must(ok_ramp(got, n, in, n, 0.25f, 1e-5f, 100, n));
                    else if (which == 2) c_gain(got, in, 0.7f, (uint32_t)n);
                    else must(ok_gain(got, n, in, n, 0.7f, n));
                }
                t[which][r] = (now() - start) / CALLS;
            }
        for (int j = 0; j < 4; j++) qsort(t[j], ROUNDS, sizeof(double), larger);
        for (int j = 0; j < 4; j += 2)
            printf("%5d samples, %s: C %7.1f ns, OkLang %7.1f ns, %.2f times that\n", n, names[j / 2], t[j][ROUNDS / 2], t[j + 1][ROUNDS / 2], t[j + 1][ROUNDS / 2] / t[j][ROUNDS / 2]);
    }
}

int main(int argc, char **argv) {
    static float bank[PHASES + 1][TAPS];
    uint8_t packed[3 * N];
    int values = 0, bad = 0;
    (void)argv;
    if (argc > 1) {
        measure();
        return 0;
    }
    interface();

    const int64_t from[] = { 0, 48000, -100, 16777000, INT32_MAX - (N - 1), INT32_MAX - (N - 1) + INT64_C(1), INT32_MIN };
    for (int k = 0; k < 7; k++) {
        numbers(in, kinds[k % 3]);
        numbers(want, audio);
        memcpy(got, want, sizeof got);
        for (int i = 0; i < N; i++) want[i] += in[i] * (0.25f + 0x1p-9f * (float)(from[k] + i));
        must(ok_fn_kb_ramp(got, N, in, N, 0.25f, 0x1p-9f, from[k], N));
        bad += differ32(got, want, N);
        gain(want, in, 0.3f, N);
        must(ok_fn_kb_gain(got, N, in, N, 0.3f, N));
        bad += differ32(got, want, N);
        values += 2 * N;
    }
    report("gain, constant and ramp", values, bad);

    values = bad = 0;
    for (int n = 1; n <= N; n += 91) {
        numbers(in, audio);
        numbers(other, moderate);
        const float scale = 1.0f / (float)n;
        for (int i = 0; i < n; i++) want[i] = in[i] * (1.0f - (float)i * scale) + other[i] * ((float)i * scale);
        must(ok_fn_kb_fade(got, n, in, n, other, n, n));
        bad += differ32(got, want, n);
        values += n;
    }
    report("fade", values, bad);

    values = bad = 0;
    for (int k = 0; k < 3; k++) {
        numbers(in, kinds[k]);
        for (int i = 0; i < N; i++) want_ints[i] = to_s24(in[i]);
        must(ok_fn_kb_to_s24(ints, N, in, N));
        must(ok_fn_kb_pack_s24(packed, sizeof packed, ints, N));
        must(ok_fn_kb_from_s32(got, N, ints, N));
        for (int i = 0; i < N; i++) {
            const uint32_t v = (uint32_t)want_ints[i], p = (uint32_t)packed[3 * i] | (uint32_t)packed[3 * i + 1] << 8 | (uint32_t)packed[3 * i + 2] << 16;
            bad += ints[i] != want_ints[i] || p != (v & 0xFFFFFFu) || bits(got[i]) != bits((float)want_ints[i] * 0x1p-31f);
        }
        values += 3 * N;
    }
    report("F32 to 24 bits, 3 bytes, and back", values, bad);

    for (int i = 0; i < 2 * N; i++) pcm[i] = (int16_t)next();
    must(ok_fn_kb_split(got, N, other, N, pcm, 2 * N, N));
    bad = 0;
    for (int i = 0; i < N; i++) bad += bits(got[i]) != bits((float)pcm[2 * i] / 32768.0f) || bits(other[i]) != bits((float)pcm[2 * i + 1] / 32768.0f);
    report("two channels of 16 bits", 2 * N, bad);

    values = bad = 0;
    for (int n = 0; n <= N; n = 2 * n + 1) {
        double m[2], sum = 0.0;
        uint32_t peak = 0;
        numbers(in, audio);
        for (int i = 0; i < n; i++) {
            const uint32_t v = bits(in[i]) & 0x7FFFFFFFu;
            if (v > peak) peak = v;
            sum += (double)in[i] * (double)in[i];
        }
        must(ok_fn_kb_meter(in, n, m, 2));
        bad += m[0] != (double)from_bits(peak) || m[1] != sum;
        values += 2;
    }
    report("meter", values, bad);

    const ok_rec_Biquad c = { 0.9f, -1.7f, 0.82f, -1.69f, 0.71f };
    float z[2] = { 0.0f, 0.0f }, z1 = 0.0f, z2 = 0.0f;
    values = bad = 0;
    for (int k = 0; k < 20; k++) {
        numbers(got, k < 10 ? audio : moderate);
        for (int i = 0; i < N; i++) {
            const float x = got[i], y = c.f_b0 * x + z1;
            z1 = c.f_b1 * x - c.f_a1 * y + z2;
            z2 = c.f_b2 * x - c.f_a2 * y;
            want[i] = y;
        }
        must(ok_fn_kb_filter(got, N, z, 2, &c));
        bad += differ32(got, want, N) + (bits(z[0]) != bits(z1)) + (bits(z[1]) != bits(z2));
        values += N + 2;
    }
    report("filter", values, bad);

    values = bad = 0;
    for (int k = 0; k < 9; k++) {
        const double ratio = 0.31 + 0.27 * k;
        int64_t made = 0;
        numbers(in, audio);
        for (int i = 0; i < PHASES + 1; i++)
            for (int j = 0; j < TAPS; j++) bank[i][j] = audio();
        const int n = resample(want, N, in, N, bank, ratio);
        must(ok_fn_kb_resample(got, N, in, N, &bank[0][0], (PHASES + 1) * TAPS, ratio, &made));
        bad += (made != n) + differ32(got, want, n);
        values += n + 1;
    }
    report("resample with a bank of filters", values, bad);

    values = bad = 0;
    float line[100] = { 0.0f }, all[5000] = { 0.0f };
    int end = 100;
    for (int n = 0; n <= 130; n += 13) {
        numbers(in, audio);
        must(ok_fn_kb_delay(line, 100, in, n));
        memcpy(all + end, in, (size_t)n * sizeof *in);
        end += n;
        bad += differ32(line, all + end - 100, 100);
        values += 100;
    }
    report("delay line", values, bad);

    uint8_t data[300], hex[41];
    bool same = false;
    memset(data, 'a', sizeof data);
    must(ok_fn_kb_sha1(hex, 41, data, 0));
    check(strcmp((const char *)hex, "da39a3ee5e6b4b0d3255bfef95601890afd80709") == 0, "SHA-1 of nothing");
    must(ok_fn_kb_sha1(hex, 41, (const uint8_t *)"abc", 3));
    check(strcmp((const char *)hex, "a9993e364706816aba3e25717850c26c9cd0d89d") == 0, "SHA-1 of abc");
    must(ok_fn_kb_is_sha1((const uint8_t *)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, "84983e441c3bd26ebaae4aa1f95129e5e54670f1", &same));
    check(same, "SHA-1 of 56 bytes");
    check(ok_fn_kb_sha1(hex, 40, data, 300) == 3, "SHA-1 without room for the end");
    for (int n = 50; n < 300; n += 7) { /* the ends of blocks, against itself with more than one call */
        must(ok_fn_kb_sha1(hex, 41, data, n));
        must(ok_fn_kb_is_sha1(data, n, (const char *)hex, &same));
        check(same, "SHA-1 again");
        hex[0] ^= 1;
        must(ok_fn_kb_is_sha1(data, n, (const char *)hex, &same));
        check(!same, "another SHA-1");
    }
    return failed;
}
