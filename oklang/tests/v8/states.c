/* states.ok against the same in C, and what a host function gets. The structs of the C side are written by hand. */
#include "states.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float target, start, step; int32_t pos, len; } coef;
typedef struct { bool on; uint8_t channels; uint16_t group; coef gain; coef send[3][2]; float out[2][256]; } track;
typedef struct { uint64_t frame; track trk[4]; float mix[2][256]; uint32_t live; bool moving[4]; } mixer;

_Static_assert(sizeof(mixer) == sizeof(ok_st_Mixer) && _Alignof(mixer) == _Alignof(ok_st_Mixer), "Mixer");
_Static_assert(offsetof(mixer, mix) == offsetof(ok_st_Mixer, f_mix) && offsetof(mixer, moving) == offsetof(ok_st_Mixer, f_moving), "Mixer");
_Static_assert(offsetof(track, send) == offsetof(ok_st_Track, f_send) && offsetof(track, out) == offsetof(ok_st_Track, f_out), "Track");

static int failed;
static void check(bool ok, const char *what) {
    if (!ok) { printf("wrong: %s\n", what); failed = 1; }
}

static float now(const coef *c) { return c->pos >= c->len ? c->target : c->start + c->step * (float)c->pos; }
static bool set(coef *c, float target, int32_t frames) {
    if (target == c->target) return c->pos < c->len;
    const float was = now(c), from = was < 1e-10f ? 0.0f : was;
    c->target = target;
    c->pos = c->len = 0;
    if (from == target || frames <= 0) return false;
    c->start = from;
    c->step = (target - from) / (float)frames;
    c->len = frames;
    return true;
}
static void add(float *d, const float *s, const coef *c, int32_t n) {
    int32_t ramp = c->len - c->pos;
    if (ramp > n) ramp = n;
    if (ramp < 0) ramp = 0;
    for (int32_t i = 0; i < ramp; i++) d[i] = d[i] + s[i] * (c->start + c->step * (float)(c->pos + i));
    for (int32_t i = ramp; i < n; i++) d[i] = d[i] + s[i] * c->target;
}
static void block(mixer *m, int32_t n) {
    memset(m->mix, 0, sizeof m->mix);
    m->live = 0;
    for (int t = 0; t < 4; t++) {
        track *k = &m->trk[t];
        if (!k->on) { memset(&k->gain, 0, sizeof k->gain); continue; }
        m->live |= 1u << t;
        for (int ch = 0; ch < 2; ch++) add(m->mix[ch], k->out[ch], &k->gain, n);
        k->gain.pos = k->gain.pos + n < k->gain.len ? k->gain.pos + n : k->gain.len;
        m->moving[t] = k->gain.pos < k->gain.len;
    }
    m->frame += (uint64_t)n;
}

/* The context is &failed here. */
int ok_host_st_report(ok_host *ctx, const ok_st_Coef *c, ok_st_Track *t, ok_st_Track *all, int64_t n, int64_t *out) {
    check((void *)ctx == (void *)&failed && n == 2 && t->f_channels == 2 && !t->f_on && t->f_out[1][255] == 0.0f && t->f_gain.f_len == 0, "what a host function gets");
    check(c->f_pos == 77 && all[1].f_group == 9 && c == &all[0].f_send[2][1], "a state inside another one");
    t->f_channels = 200;
    all[0].f_group = 5;
    *out = 3;
    return 0;
}

int main(void) {
    ok_st_Mixer *a = calloc(1, sizeof *a);
    mixer *b = calloc(1, sizeof *b);
    uint32_t seed = 1;
    if (!a || !b) return 2;
    for (int t = 0; t < 4; t++) for (int ch = 0; ch < 2; ch++) for (int i = 0; i < 256; i++) {
        seed = seed * 1664525u + 1013904223u;
        a->f_trk[t].f_out[ch][i] = b->trk[t].out[ch][i] = (float)(int32_t)seed / 2147483648.0f;
    }
    for (int round = 0; round < 400; round++) {
        seed = seed * 1664525u + 1013904223u;
        const int t = (int)(seed >> 8 & 3), n = (int)(seed >> 12 & 255) + 1;
        const float target = (float)(seed >> 20 & 7) / 5.0f;
        bool moved = false;
        a->f_trk[t].f_on = b->trk[t].on = (seed >> 24 & 7) != 0;
        check(ok_fn_st_set(&a->f_trk[t].f_gain, target, n * 3, &moved) == 0 && moved == set(&b->trk[t].gain, target, n * 3), "st_set");
        check(ok_fn_st_block(a, n) == 0, "st_block");
        block(b, n);
        check(memcmp(a, b, sizeof *a) == 0, "the mixer after a block"); /* there is no padding that anybody changes */
    }
    check(ok_fn_st_block(a, 257) == 3 && ok_fn_st_block(a, -1) == 3, "a block that is too long");
    a->f_trk[1].f_send[2][1].f_pos = 77;
    a->f_trk[2].f_group = 9;
    int64_t r = 0;
    check(ok_fn_st_host((ok_host *)(void *)&failed, a, &r) == 0 && r == 3200 && a->f_trk[0].f_channels == 200 && a->f_trk[1].f_group == 5 && a->f_trk[0].f_out[0][3] == 0.0f, "st_host");
    free(a);
    free(b);
    return failed;
}
