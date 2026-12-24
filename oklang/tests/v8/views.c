/* Runs views.ok against the same mixer in C, on structs that are declared in views.h and one that the OkLang program defines: after each step
 * all bytes of both are the same, also those that no view shows. views.py builds it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "views.gen.h" /* 'ok header' of views.ok; it includes views.h and defines struct mx_mixer */

enum { FRAMES = 32, BLOCKS = 300 };
static int failures;
#define CHECK(x) do { if (!(x)) { failures++; fprintf(stderr, "%d: %s\n", __LINE__, #x); } } while (0)

static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }

/* ---------- the mixer in C */

static float now(const ok_st_Coef *c) { return c->f_pos >= c->f_len ? c->f_target : c->f_start + c->f_step * (float)c->f_pos; }

static void set(ok_st_Coef *c, float target, int32_t frames) {
    const float at = now(c);
    c->f_target = target;
    c->f_start = at;
    c->f_step = (target - at) / (float)frames;
    c->f_pos = 0;
    c->f_len = frames;
}

static int message(mx_mixer *m, const mx_msg *msg) {
    m->last.param = msg->param;
    if (msg->strip >= MX_TRACKS) { m->dropped++; return MX_ERR_INVALID; }
    ok_st_Track *t = &m->trk[msg->strip];
    if (msg->param == MX_PARAM_MUTE) { t->f_mute = msg->value.u != 0; return MX_OK; }
    if (msg->param == MX_PARAM_OUT) { t->f_out = msg->value.i < 0 ? MX_NO_GROUP : (uint16_t)msg->value.i; return MX_OK; }
    if (msg->param != MX_PARAM_GAIN) { m->dropped++; return MX_ERR_INVALID; }
    if (msg->frame == MX_FRAME_NOW || msg->frame <= m->frame) { set(&t->f_gain, msg->value.f, 16); return MX_OK; }
    if (m->pend_n >= MX_MAX_TIMED) { m->dropped++; return MX_ERR_FULL; }
    ok_st_Timed *p = &m->pend[m->pend_n++];
    p->f_frame = msg->frame;
    p->f_strip = msg->strip;
    p->f_bits = msg->value.u;
    return MX_OK;
}

static void add(float *d, const float *s, const ok_st_Coef *g, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) d[i] += s[i] * (g->f_pos < g->f_len ? g->f_start + g->f_step * (float)(g->f_pos + (int32_t)i) : g->f_target);
}

static void mix(mx_mixer *m, const mx_io *io) {
    const uint32_t n = io->nframes;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < m->pend_n; i++) {
        if (m->pend[i].f_frame > m->frame) { m->pend[kept++] = m->pend[i]; continue; }
        float target;
        memcpy(&target, &m->pend[i].f_bits, sizeof target);
        set(&m->trk[m->pend[i].f_strip].f_gain, target, 16);
    }
    m->pend_n = kept;
    for (int side = 0; side < 2; side++) memset(m->tmp[side], 0, n * sizeof(float));
    for (int t = 0; t < MX_TRACKS; t++) {
        ok_st_Track *k = &m->trk[t];
        for (int side = 0; side < 2; side++) {
            const float *in = io->track_in[t][side];
            if (!in) continue;
            for (uint32_t i = 0; i < n; i++) {
                const float a = fabsf(in[i]);
                if (a > k->f_peak[side]) k->f_peak[side] = a;
                if (a > 1.0f) k->f_clip[side]++;
            }
            if (k->f_mute) continue;
            add(m->tmp[side], in, &k->f_gain, n);
            for (int j = 0; k->f_out < MX_BUSES && j < MX_OUTPUTS; j++) {
                float *out = io->bus_out[k->f_out][j][side];
                for (uint32_t i = 0; out && i < n; i++) out[i] += m->tmp[side][i] * 0.5f;
            }
        }
        k->f_gain.f_pos = k->f_gain.f_pos + (int32_t)n < k->f_gain.f_len ? k->f_gain.f_pos + (int32_t)n : k->f_gain.f_len;
    }
    if (io->out_left) memmove(io->out_left, m->tmp[0], n * sizeof(float));
    if (io->out_right) memmove(io->out_right, m->tmp[1], n * sizeof(float));
    m->frame = io->frame + n;
}

static void collect(mx_mixer *m, mx_meters *out) {
    out->frame = m->frame;
    out->last = (mx_param)m->last.param;
    out->sum = 0;
    for (int t = 0; t < MX_TRACKS; t++)
        for (int side = 0; side < 2; side++) {
            out->track_in[t][side] = m->trk[t].f_peak[side];
            out->clip[t][side] = m->trk[t].f_clip[side];
            out->sum += (double)m->trk[t].f_peak[side];
            m->trk[t].f_peak[side] = 0;
            m->trk[t].f_clip[side] = 0;
        }
    out->spectrum.ready = out->sum > 0;
    memcpy(out->spectrum.level[1], out->spectrum.level[0], 5);
}

/* ---------- both */

static float *samples(void) {
    float *p = malloc(FRAMES * sizeof *p); /* of the exact size, for AddressSanitizer */
    if (!p) exit(2);
    for (int i = 0; i < FRAMES; i++) p[i] = ((float)rnd(2001) - 1000.0f) / 800.0f;
    return p;
}

static mx_mixer *new_mixer(void) {
    mx_mixer *m = calloc(1, sizeof *m); /* the program has defined the struct, so C knows its size */
    if (!m) exit(2);
    memset(&m->last, 0x5A, sizeof m->last);
    m->cfg = (mx_config){ 48000, FRAMES };
    for (int side = 0; side < 2; side++) m->tmp[side] = samples();
    m->own_len = 24;
    m->own = calloc(1, m->own_len);
    if (!m->own) exit(2);
    return m;
}

/* All but the pointers, and what is behind those. */
static bool same(const mx_mixer *a, const mx_mixer *b) {
    mx_mixer x = *b;
    memcpy(x.tmp, a->tmp, sizeof x.tmp);
    x.own = a->own;
    return memcmp(a, &x, sizeof x) == 0 && memcmp(a->own, b->own, a->own_len) == 0;
}

static void blocks(void) {
    mx_mixer *a = new_mixer(), *b = new_mixer();
    int64_t result = 0;
    CHECK(ok_fn_mx_start(a) == 0 && ok_fn_mx_start(b) == 0);
    for (int block = 0; block < BLOCKS; block++) {
        for (uint32_t k = rnd(6); k > 0; k--) {
            mx_msg msg;
            memset(&msg, (int)rnd(256), sizeof msg); /* what no view shows is anything */
            msg.frame = rnd(3) ? MX_FRAME_NOW : (uint64_t)(block + (int)rnd(4)) * FRAMES;
            msg.param = (uint8_t)rnd(rnd(8) ? 3 : 256);
            msg.strip = (uint16_t)rnd(rnd(8) ? MX_TRACKS : 65536);
            if (msg.param == MX_PARAM_GAIN) msg.value.f = (float)rnd(100) / 50.0f;
            else msg.value.i = (int32_t)rnd(4) - 1;
            const mx_msg before = msg;
            const int want = message(b, &msg);
            CHECK(ok_fn_mx_message(a, &msg, msg.value.i, &result) == 0 && result == want && memcmp(&msg, &before, sizeof msg) == 0);
            CHECK(same(a, b));
        }
        /* A few buffers, for everything: outputs can be the same one, and nothing is connected everywhere. */
        float *in[4], *out[2][4];
        for (int i = 0; i < 4; i++) {
            in[i] = samples();
            out[0][i] = samples();
            out[1][i] = malloc(FRAMES * sizeof(float));
            if (!out[1][i]) exit(2);
            memcpy(out[1][i], out[0][i], FRAMES * sizeof(float));
        }
        mx_io io[2];
        for (int v = 0; v < 2; v++) { /* the same choice twice */
            const uint32_t old = seed;
            memset(&io[v], 0, sizeof io[v]);
            io[v].frame = (uint64_t)block * FRAMES;
            io[v].nframes = FRAMES;
            for (int t = 0; t < MX_TRACKS; t++)
                for (int side = 0; side < 2; side++) io[v].track_in[t][side] = rnd(3) ? in[rnd(4)] : NULL;
            io[v].out_left = rnd(5) ? out[v][rnd(4)] : NULL;
            io[v].out_right = rnd(5) ? out[v][rnd(4)] : NULL;
            for (unsigned k = 0; k < MX_BUSES; k++)
                for (int j = 0; j < MX_OUTPUTS; j++)
                    for (int side = 0; side < 2; side++) io[v].bus_out[k][j][side] = rnd(2) ? out[v][rnd(4)] : NULL;
            if (v == 0) seed = old;
        }
        CHECK(ok_fn_mx_mix(a, &io[0]) == 0);
        mix(b, &io[1]);
        CHECK(same(a, b));
        for (int i = 0; i < 4; i++) {
            CHECK(memcmp(out[0][i], out[1][i], FRAMES * sizeof(float)) == 0);
            free(in[i]);
            free(out[0][i]);
            free(out[1][i]);
        }
        if (block % 7 == 0) {
            mx_meters x, y;
            memset(&x, 0xA5, sizeof x);
            memset(&y, 0xA5, sizeof y);
            CHECK(ok_fn_mx_collect(a, &x) == 0);
            collect(b, &y);
            CHECK(memcmp(&x, &y, sizeof x) == 0 && same(a, b)); /* 'reserved' and the padding, too */
        }
    }
    CHECK(a->dropped > 10);
    a->pend_n = MX_MAX_TIMED + 1; /* what C may not do is found by a test, and nothing else is read */
    CHECK(ok_fn_mx_due(a) == 3);
    a->pend_n = 0;
    a->dropped = SIZE_MAX; /* no Int: status 4, and nothing is stored */
    mx_msg msg;
    memset(&msg, 0xFF, sizeof msg);
    result = 77;
    CHECK(ok_fn_mx_message(a, &msg, 0, &result) == 4 && result == 77 && a->dropped == SIZE_MAX);
    for (int v = 0; v < 2; v++) {
        mx_mixer *m = v ? b : a;
        free(m->tmp[0]);
        free(m->tmp[1]);
        free(m->own);
        free(m);
    }
}

static void names(void) {
    mx_mixer *m = new_mixer();
    int64_t result = 0;
    mx_track_model *t = malloc(sizeof *t), init = { .id = 7, .gain_db = -61.0f };
    if (!t) exit(2);
    memset(&init.extra, 0x77, sizeof init.extra);
    memcpy(t, &init, sizeof *t); /* the only way to give a const member its value here */
    strcpy(t->outputs[1].device, "hw:1");
    strcpy(t->outputs[2].device, "hw:2");
    CHECK(ok_fn_mx_find(t, "hw:2", &result) == 0 && result == 2);
    CHECK(ok_fn_mx_find(t, "", &result) == 0 && result == -1);
    CHECK(ok_fn_mx_find(t, "hw", &result) == 0 && result == -1);
    CHECK(ok_fn_mx_rename(m, t, "B\xC3\xA4nd", &result) == 0 && result == 5 && strcmp(t->name, "B\xC3\xA4nd") == 0 && strcmp(m->name, "B\xC3\xA4nd") == 0);
    CHECK(strcmp(t->outputs[1].device, "hw:1B\xC3\xA4nd") == 0 && t->outputs[2].left == 9 && t->mute && t->id == 7);
    CHECK(memcmp(&t->extra, &init.extra, sizeof init.extra) == 0);
    memset(t->outputs[0].device, 'x', MX_NAME_LEN); /* without a 0 */
    result = 77;
    CHECK(ok_fn_mx_find(t, "hw:2", &result) == 3 && result == 77);

    char *ring = malloc(20);
    if (!ring) exit(2);
    for (int i = 0; i < 20; i++) ring[i] = (char)(i * 13);
    mx_span part[2] = { { ring + 12, 8 }, { ring, 5 } };
    uint64_t h = 0;
    for (int k = 0; k < 2; k++)
        for (size_t i = 0; i < part[k].len; i++) h = h * 31 + ((const unsigned char *)part[k].ptr)[i];
    CHECK(ok_fn_mx_read(m, part, 2, &result) == 0 && (uint64_t)result == h && memcmp(m->own, ring + 12, 8) == 0 && memcmp((char *)m->own + 8, ring, 5) == 0);
    part[0] = (mx_span){ NULL, SIZE_MAX }; /* not connected: nobody looks at the length */
    CHECK(ok_fn_mx_read(m, part, 2, &result) == 0);
    part[0].ptr = ring;
    result = 77;
    CHECK(ok_fn_mx_read(m, part, 2, &result) == 4 && result == 77);
    CHECK(ok_fn_mx_keep((uint8_t *)m->own, 2, (const uint8_t *)ring, 3) == 3);
    free(ring);
    free(t);
    free(m->tmp[0]);
    free(m->tmp[1]);
    free(m->own);
    free(m);
}

int main(void) {
    blocks();
    names();
    return failures != 0;
}
