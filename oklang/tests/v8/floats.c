/* Calls the functions of v8floats.ok, and has the host functions for them. Prints what is wrong. */
#include "v8floats.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

struct context { const uint32_t *bits; int64_t calls; };

static int failed;
static void check(bool ok, const char *what) {
    if (!ok) { printf("wrong: %s\n", what); failed = 1; }
}

static uint32_t bits(const float *x) { uint32_t u; memcpy(&u, x, sizeof u); return u; }
static uint64_t bits64(const double *x) { uint64_t u; memcpy(&u, x, sizeof u); return u; }
static struct context *context(ok_host *ctx) { return (struct context *)(void *)ctx; }

/* Memory is copied here, so that this file cannot change a bit either. */
int ok_host_v8_give(ok_host *ctx, int64_t i, float *out) { memcpy(out, context(ctx)->bits + i, sizeof *out); return 0; }
int ok_host_v8_give64(ok_host *ctx, double *out) { const uint64_t u = 0x7ff0000000000123u; (void)ctx; memcpy(out, &u, sizeof *out); return 0; }
int ok_host_v8_point(ok_host *ctx, ok_rec_Point *out) {
    const uint32_t x = 0x7fa00001u;
    const uint64_t y = 0xfff4000000000001u;
    (void)ctx;
    out->f_n = 7;
    memcpy(&out->f_x, &x, sizeof x);
    memcpy(&out->f_y, &y, sizeof y);
    return 0;
}
int ok_host_v8_take(ok_host *ctx, float x, const ok_rec_Point *p, double y) {
    struct context *c = context(ctx);
    check(bits(&x) == c->bits[c->calls], "bits of an F32 from and to the host");
    check(bits(&p->f_x) == 0x7fa00001u && p->f_n == 7 && bits64(&p->f_y) == 0xfff4000000000001u, "bits of a record from and to the host");
    check(bits64(&y) == 0x7ff0000000000123u, "bits of an F64 from and to the host");
    c->calls++;
    return 0;
}

static int64_t as_int(uint32_t u) { int32_t i; memcpy(&i, &u, sizeof i); return i; }

/* Every way for one pattern. */
static bool same(uint32_t u) {
    float x, y;
    int64_t a = 0, b = 0, c = 0, d = 0, e = 0;
    memcpy(&x, &u, sizeof x);
    if (ok_fn_v8_same(x, &y) != 0 || bits(&y) != u) return false;
    if (ok_fn_v8_bits(x, &a) != 0 || ok_fn_v8_carry(x, true, &b) != 0 || ok_fn_v8_carry(x, false, &c) != 0) return false;
    if (ok_fn_v8_both(u, &d) != 0 || ok_fn_v8_both(as_int(u), &e) != 0) return false;
    if (a != as_int(u) || b != a || c != a || d != a || e != a) return false;
    if (ok_fn_v8_from_bits(u, &y) != 0 || bits(&y) != u) return false;
    return ok_fn_v8_from_bits(as_int(u), &y) == 0 && bits(&y) == u;
}

int main(void) {
    /* The types are exactly these. */
    int (*const mixed)(float, double, double *) = ok_fn_v8_mixed;
    int (*const from_bits)(int64_t, float *) = ok_fn_v8_from_bits;
    int (*const f32_bits)(float, int64_t *) = ok_fn_v8_bits;
    int (*const give)(ok_host *, int64_t, float *) = ok_host_v8_give;
    int (*const take)(ok_host *, float, const ok_rec_Point *, double) = ok_host_v8_take;
    check(from_bits != NULL && f32_bits != NULL && give != NULL && take != NULL, "functions");

    double y = 7.0;
    check(mixed(3.0f, 0.25, &y) == 0 && y == 1.625, "v8_mixed");

    /* Signaling and quiet NaNs with each sign, infinities, zeros, subnormals, and a part of all patterns. */
    static const uint32_t edges[] = { 0x7f800001u, 0x7fbfffffu, 0x7fc00000u, 0x7fffffffu, 0xff800001u, 0xffbfffffu, 0xffc00000u, 0xffffffffu, 0x7fa00001u,
                                      0x7f800000u, 0xff800000u, 0u, 0x80000000u, 1u, 0x80000001u, 0x007fffffu, 0x00800000u, 0x3f800000u, 0x7f7fffffu };
    enum { EDGES = sizeof edges / sizeof *edges };
    int bad = 0;
    for (int i = 0; i < EDGES; i++) bad += !same(edges[i]);
    for (uint32_t i = 0; i < 70000; i++) bad += !same(i * 61357u);
    check(bad == 0, "the bits of a number that is only moved");

    float x = 5.0f;
    check(from_bits(INT64_C(0x100000000), &x) == 4 && from_bits(-INT64_C(0x80000001), &x) == 4 && x == 5.0f, "what is not the bits of an F32");

    struct context c = { edges, 0 };
    int64_t sum = 0, want = 0;
    for (int i = 0; i < EDGES; i++) want += as_int(edges[i]) ^ as_int(0x7fa00001u);
    check(ok_fn_v8_hosts((ok_host *)(void *)&c, EDGES, &sum) == 0 && sum == want && c.calls == EDGES, "v8_hosts");

    uint8_t out[3] = { 0, 0, 0 };
    int64_t r = 12345;
    check(ok_fn_v8_convert(1.5f, 2.5, out, 3, &r) == 0 && r == (1 ^ 2) && out[2] == 3, "v8_convert");
    r = 12345;
    memset(out, 0, sizeof out);
    check(ok_fn_v8_convert(NAN, 2.5, out, 3, &r) == 9 && out[0] == 1 && out[1] == 0 && r == 12345, "v8_convert of a NaN");
    memset(out, 0, sizeof out);
    check(ok_fn_v8_convert(1.0f, INFINITY, out, 3, &r) == 9 && out[0] == 1 && out[1] == 2 && out[2] == 0 && r == 12345, "v8_convert of an infinity");
    check(ok_fn_v8_convert(1.0f, 0x1p+63, out, 3, &r) == 9 && ok_fn_v8_convert(1.0f, -0x1p+63, out, 3, &r) == 0 && r == (1 ^ INT64_MIN), "v8_convert at both ends of Int");
    return failed;
}
