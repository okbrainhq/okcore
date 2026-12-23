/* The loops of kernels.ok, written by hand in C, and both on the same numbers. Each line of the output says
 * how many results were compared and how many have other bits. Compile this file with -ffp-contract=off. */
#include "kernels.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { N = 4096 };
static float in[N], got[N], want[N];
static int16_t pcm[N], got16[N], want16[N];
static uint8_t got24[3 * N], want24[3 * N];
static uint64_t state = 88172645463325252u;
static int failed;

static uint8_t *bytes(float *x) { return (uint8_t *)(void *)x; }
static uint32_t bits(float x) { uint32_t u; memcpy(&u, &x, sizeof u); return u; }
static float from_bits(uint32_t u) { float x; memcpy(&x, &u, sizeof x); return x; }

static uint32_t next(void) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (uint32_t)(state >> 16);
}

static float audio(void) { return (float)((double)(int32_t)next() * 0x1p-31); } /* -1 to 1 */
static float moderate(void) { return audio() * (float)(1 << next() % 12); }
static float any(void) { return from_bits(next()); } /* also infinite, subnormal and NaN */

static void fill(float *x, float (*number)(void)) {
    for (int i = 0; i < N; i++) x[i] = number();
}

static int differ32(const float *a, const float *b, int n) { /* a NaN can be any NaN */
    int bad = 0;
    for (int i = 0; i < n; i++) bad += a[i] != a[i] ? b[i] == b[i] : bits(a[i]) != bits(b[i]);
    return bad;
}

static int differ64(double a, double b) { return memcmp(&a, &b, sizeof a) != 0; }

static void report(const char *name, int values, int differ) {
    printf("%s: %d values, %d differ\n", name, values, differ);
    if (differ) failed = 1;
}

static void must(int status) {
    if (status != 0) { printf("status %d\n", status); exit(1); }
}

/* ---------- the kernels in C */

static void ramp(float *out, const float *x, float start, float step, int64_t from, int n) {
    for (int i = 0; i < n; i++) out[i] += x[i] * (start + step * (float)(from + i));
}

static int32_t float_to_s24(float f) {
    const float v = f * 8388608.0f;
    if (!(v > -8388608.0f)) return -8388608; /* also a NaN */
    if (v > 8388607.0f) return 8388607;
    return (int32_t)lrintf(v);
}

static int16_t float_to_s16(float f) {
    const float v = f * 32768.0f;
    if (!(v > -32768.0f)) return -32768;
    if (v > 32767.0f) return 32767;
    return (int16_t)lrintf(v);
}

static float peak(const float *x, int n, float last) {
    uint32_t m = bits(last);
    for (int i = 0; i < n; i++) {
        const uint32_t v = bits(x[i]) & 0x7FFFFFFFu;
        if (v > m) m = v;
    }
    return from_bits(m);
}

static double rms(const float *x, int n) {
    double sum = 0.0;
    for (int i = 0; i < n; i++) sum += (double)x[i] * (double)x[i];
    return sqrt(sum / n);
}

typedef struct { float b0, b1, b2, a1, a2; } biquad;

static biquad design(double rate, double hz, double q, double db) {
    const double a = pow(10.0, db / 40.0), w = 2.0 * 3.14159265358979323846 * fmin(hz / rate, 0.45);
    const double alpha = sin(w) / (2.0 * q), a0 = 1.0 + alpha / a;
    return (biquad){ (float)((1.0 + alpha * a) / a0), (float)(-2.0 * cos(w) / a0), (float)((1.0 - alpha * a) / a0),
                     (float)(-2.0 * cos(w) / a0), (float)((1.0 - alpha / a) / a0) };
}

static float filter(float *out, const float *x, int n, const biquad *c) {
    float z1 = 0.0f, z2 = 0.0f;
    for (int i = 0; i < n; i++) {
        const float y = c->b0 * x[i] + z1;
        z1 = c->b1 * x[i] - c->a1 * y + z2;
        z2 = c->b2 * x[i] - c->a2 * y;
        if (fabsf(z1) < 1e-20f) z1 = 0.0f;
        out[i] = y;
    }
    return z1;
}

static float db_to_linear(float db) { return db <= -150.0f ? 0.0f : powf(10.0f, db * 0.05f); }

static void soft_clip(float *out, const float *x, int n, float drive_db) {
    const float drive = db_to_linear(drive_db), makeup = 1.0f / tanhf(drive);
    for (int i = 0; i < n; i++) out[i] = tanhf(x[i] * drive) * makeup;
}

static float fast_log2(float x) {
    const uint32_t u = bits(x);
    const int e = (int)(u >> 23 & 255u) - 127;
    const float t = from_bits((u & 0x7FFFFFu) | 0x3F800000u) - 1.0f;
    return (float)e + t * (1.0f + (t - 1.0f) * (-0.42286531f + 0.15922010f * t));
}

static float fast_exp2(float x) {
    x = fminf(fmaxf(x, -126.0f), 127.0f);
    int i = (int)x;
    if ((float)i > x) i--;
    const float t = x - (float)i;
    return from_bits((uint32_t)(i + 127) << 23) * (1.0f + t * (0.6958f + t * (0.2252f + t * 0.0790f)));
}

static double resample(float *out, const float *x, int n, int frames, double ratio) {
    double at = 0.0;
    for (int i = 0; i < n; i++) {
        const int k = (int)at;
        if (k + 1 >= frames) break;
        const float t = (float)(at - (double)k);
        out[i] = x[k] + (x[k + 1] - x[k]) * t;
        at += ratio;
    }
    return at;
}

static double bessel(double x) {
    const double q = x * x / 4.0;
    double term = 1.0, sum = 1.0;
    for (int k = 1; k < 200; k++) {
        term *= q / ((double)k * (double)k);
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

static void window(float *out, int taps, double beta) {
    for (int i = 0; i < taps; i++) {
        const double t = (double)i - (double)(taps - 1) * 0.5, r = t / ((double)taps * 0.5);
        const double sinc = fabs(t) < 1e-9 ? 1.0 : sin(3.14159265358979323846 * t) / (3.14159265358979323846 * t);
        out[i] = (float)(sinc * bessel(beta * sqrt(fmax(0.0, 1.0 - r * r))) / bessel(beta));
    }
}

static void noise(float *out, int n, uint32_t seed) {
    for (int i = 0; i < n; i++) {
        seed = seed * 1664525u + 1013904223u;
        out[i] = (float)((int64_t)seed - 0x80000000LL) * 4.656612873077393e-10f;
    }
}

/* ---------- both */

int main(void) {
    int values = 0, bad = 0;
    float (*const kinds[])(void) = { audio, moderate, any };

    for (int k = 0; k < 3; k++) {
        const int64_t from[] = { 0, 48000, 16777000 }; /* the last one passes 2^24 */
        fill(in, kinds[k]);
        fill(want, audio);
        memcpy(got, want, sizeof got);
        ramp(want, in, 0.25f, 1.0f / 480.0f, from[k], N);
        must(ok_fn_k_ramp(bytes(got), sizeof got, bytes(in), sizeof in, 0.25f, 1.0f / 480.0f, from[k], N));
        values += N;
        bad += differ32(got, want, N);
    }
    report("gain ramp, F32", values, bad);

    values = bad = 0;
    for (int k = 0; k < 3; k++) {
        fill(in, kinds[k]);
        for (int i = 0; i < N; i++) {
            const uint32_t v = (uint32_t)float_to_s24(in[i]);
            want24[3 * i] = (uint8_t)v, want24[3 * i + 1] = (uint8_t)(v >> 8), want24[3 * i + 2] = (uint8_t)(v >> 16);
            want16[i] = float_to_s16(in[i]);
        }
        must(ok_fn_k_float_to_s24(got24, sizeof got24, bytes(in), sizeof in, N));
        must(ok_fn_k_float_to_s16(got16, N, bytes(in), sizeof in, N));
        values += 2 * N;
        for (int i = 0; i < N; i++) bad += (memcmp(got24 + 3 * i, want24 + 3 * i, 3) != 0) + (got16[i] != want16[i]);
    }
    report("F32 to 24 and 16 bits", values, bad);

    for (int i = 0; i < N; i++) pcm[i] = (int16_t)next(), want[i] = (float)pcm[i] / 32768.0f;
    must(ok_fn_k_s16_to_float(bytes(got), sizeof got, pcm, N, N));
    report("16 bits to F32", N, differ32(got, want, N));

    values = bad = 0;
    for (int k = 0; k < 3; k++)
        for (int n = 1; n <= N; n *= 2) {
            float a, b = peak(in, n, 0.125f);
            double c = 0.0, d;
            must(ok_fn_k_peak(bytes(in), sizeof in, n, 0.125f, &a));
            bad += bits(a) != bits(b);
            fill(in, k == 2 ? audio : moderate);
            must(ok_fn_k_rms(bytes(in), sizeof in, n, &c));
            d = rms(in, n);
            bad += differ64(c, d);
            values += 2;
        }
    report("peak and RMS", values, bad);

    values = bad = 0;
    for (int k = 0; k < 40; k++) {
        const double hz = 20.0 * pow(1000.0, k / 39.0), q = 0.3 + k * 0.2, db = k - 20.0;
        const biquad c = design(48000.0, hz, q, db);
        const float b[5] = { c.b0, c.b1, c.b2, c.a1, c.a2 };
        ok_rec_Biquad r;
        must(ok_fn_k_design(48000.0, hz, q, db, &r));
        const float a[5] = { r.f_b0, r.f_b1, r.f_b2, r.f_a1, r.f_a2 };
        fill(in, k % 2 ? audio : moderate);
        for (int i = N / 2; i < N; i++) in[i] = 0.0f; /* the end fades to very small numbers */
        const float z = filter(want, in, N, &c);
        float y;
        must(ok_fn_k_biquad(bytes(got), sizeof got, bytes(in), sizeof in, N, &r, &y));
        values += 5 + N + 1;
        bad += differ32(a, b, 5) + differ32(got, want, N) + differ32(&y, &z, 1);
    }
    report("filter: design in F64, F32 samples", values, bad);

    values = bad = 0;
    for (int k = 0; k < 12; k++) {
        fill(in, k % 2 ? audio : moderate);
        soft_clip(want, in, N, (float)k * 3.7f - 6.0f);
        must(ok_fn_k_soft_clip(bytes(got), sizeof got, bytes(in), sizeof in, N, (float)k * 3.7f - 6.0f));
        values += N;
        bad += differ32(got, want, N);
    }
    report("soft clip with tanh and pow", values, bad);

    values = bad = 0;
    for (int i = 0; i < 100000; i++) {
        const float x = i % 2 ? fabsf(any()) : moderate();
        float a, b;
        if (x != x) continue;
        must(ok_fn_k_log2(x, &a));
        must(ok_fn_k_exp2(x, &b));
        const float c = fast_log2(x), d = fast_exp2(x);
        values += 2;
        bad += differ32(&a, &c, 1) + differ32(&b, &d, 1);
    }
    report("log2 and exp2 from the bits", values, bad);

    values = bad = 0;
    for (int k = 0; k < 8; k++) {
        const double ratio = 0.3 + k * 0.23;
        double a;
        fill(in, audio);
        memset(want, 0, sizeof want);
        memset(got, 0, sizeof got);
        const double b = resample(want, in, N, N, ratio);
        must(ok_fn_k_resample(bytes(got), sizeof got, bytes(in), sizeof in, N, N, ratio, &a));
        values += N + 1;
        bad += differ32(got, want, N) + differ64(a, b);
    }
    report("resample, F64 position", values, bad);

    values = bad = 0;
    for (int taps = 1; taps < 200; taps += 9) {
        window(want, taps, 4.0 + taps * 0.05);
        must(ok_fn_k_window(bytes(got), sizeof got, taps, 4.0 + taps * 0.05));
        values += taps;
        bad += differ32(got, want, taps);
    }
    report("Kaiser window with sin and sqrt, F64", values, bad);

    noise(want, N, 12345u);
    must(ok_fn_k_noise(bytes(got), sizeof got, N, 12345));
    report("noise from a hash", N, differ32(got, want, N));
    return failed;
}
