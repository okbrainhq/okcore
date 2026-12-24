/* Runs externs.ok against the same in C, with a real JSON tree, a file in memory that reads in small pieces and fails, and a writer whose text grows
 * while OkLang writes. externs.py builds it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "externs.gen.h" /* 'ok header' of externs.ok; it includes externs.h */

static int failures;
#define CHECK(x) do { if (!(x)) { failures++; fprintf(stderr, "%d: %s\n", __LINE__, #x); } } while (0)

static uint64_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 6364136223846793005u + 1442695040888963407u; return (uint32_t)((seed >> 33) % n); }

/* ---------- JSON */

enum kind { NUL, BOOLEAN, NUMBER, STRING, ARRAY, OBJECT };
struct bm_json { enum kind kind; bool b; double n; char s[24]; size_t len; bm_json *item[12]; const char *key[12]; };
struct bm_json_out { char *text; size_t len; };

static bm_json *make(enum kind kind) {
    bm_json *v = calloc(1, sizeof *v);
    if (!v) exit(2);
    v->kind = kind;
    return v;
}
static bm_json *number(double n) { bm_json *v = make(NUMBER); v->n = n; return v; }
static bm_json *string(const char *s) { bm_json *v = make(STRING); v->len = strlen(s); memcpy(v->s, s, v->len); return v; }
static void put(bm_json *v, const char *key, bm_json *item) { v->key[v->len] = key; v->item[v->len++] = item; }
static void release(bm_json *v) {
    if (!v) return;
    for (size_t i = 0; i < v->len && v->kind >= ARRAY; i++) release(v->item[i]);
    free(v);
}

const bm_json *bm_json_get(const bm_json *v, const char *key) {
    for (size_t i = 0; v && v->kind == OBJECT && i < v->len; i++)
        if (strcmp(v->key[i], key) == 0) return v->item[i];
    return NULL;
}
size_t bm_json_len(const bm_json *v) { return v && v->kind >= ARRAY ? v->len : 0; }
const bm_json *bm_json_at(const bm_json *v, size_t i) { return i < bm_json_len(v) ? v->item[i] : NULL; }
double bm_json_num(const bm_json *v, double dflt) { return v && v->kind == NUMBER ? v->n : dflt; }
bool bm_json_bool(const bm_json *v, bool dflt) { return v && v->kind == BOOLEAN ? v->b : dflt; }
const char *bm_json_strn(const bm_json *v, size_t *len) {
    if (!v || v->kind != STRING) return NULL;
    *len = v->len;
    return v->s;
}
bool bm_json_int(const bm_json *v, int64_t lo, int64_t hi, int64_t *out) {
    if (!v || v->kind != NUMBER || v->n < (double)lo || v->n > (double)hi || v->n != (double)(int64_t)v->n) return false;
    *out = (int64_t)v->n;
    return true;
}
int64_t ex_json_text(const bm_json *v, char *out, size_t size) {
    size_t n = 0;
    const char *s = bm_json_strn(v, &n);
    if (!s || n > size) return -1;
    memcpy(out, s, n);
    return (int64_t)n;
}

static void more(bm_json_out *o, const char *s, size_t n) { /* moves its text each time: nobody has a view of it */
    char *t = malloc(o->len + n + 1);
    if (!t) exit(2);
    if (o->len) memcpy(t, o->text, o->len);
    if (n) memcpy(t + o->len, s, n);
    t[o->len += n] = 0;
    free(o->text);
    o->text = t;
}
void bm_json_begin_object(bm_json_out *o) { more(o, "{", 1); }
void bm_json_end_object(bm_json_out *o) { more(o, "}", 1); }
void bm_json_key(bm_json_out *o, const char *key) { more(o, key, strlen(key)); more(o, ":", 1); }
void bm_json_put_num(bm_json_out *o, double v) { char b[40]; more(o, b, (size_t)snprintf(b, sizeof b, "%.17g ", v)); }
void bm_json_put_strn(bm_json_out *o, const char *s, size_t len) { more(o, s, len); more(o, " ", 1); }

/* ---------- a file */

struct bm_file { uint8_t data[64]; size_t size; size_t most; int fail_after, calls; };

int64_t bm_file_pread(bm_file *f, void *buf, size_t n, uint64_t offset) {
    if (++f->calls > f->fail_after) return BM_ERR_IO;
    if (offset >= f->size) return 0;
    if (n > f->size - offset) n = f->size - (size_t)offset;
    if (n > f->most) n = f->most;
    memcpy(buf, f->data + offset, n);
    return (int64_t)n;
}
int bm_file_pwrite(bm_file *f, const void *buf, size_t n, uint64_t offset) {
    if (++f->calls > f->fail_after || offset + n > sizeof f->data) return BM_ERR_IO;
    memcpy(f->data + offset, buf, n);
    if (offset + n > f->size) f->size = (size_t)offset + n;
    return 0;
}
const char *bm_strerror(int err) { return err == BM_ERR_IO ? "input/output error" : "?"; }

/* ---------- the same in C */

static int64_t c_load(ex_mixer *m, const bm_json *root) {
    const bm_json *const tracks = bm_json_get(root, "tracks");
    if (!tracks) return -1;
    const size_t n = bm_json_len(tracks) < BM_MAX_TRACKS ? bm_json_len(tracks) : BM_MAX_TRACKS;
    for (size_t i = 0; i < n; i++) {
        const bm_json *const v = bm_json_at(tracks, i);
        ex_track *const t = &m->tracks[i];
        size_t len = 0;
        const char *const name = bm_json_strn(bm_json_get(v, "name"), &len);
        t->gain = bm_db_to_gain((float)bm_json_num(bm_json_get(v, "gain_db"), 0));
        t->pan = (float)bm_json_num(bm_json_get(v, "pan"), 0);
        t->mute = bm_json_bool(bm_json_get(v, "mute"), false);
        t->name_len = 0;
        if (name && len <= sizeof t->name) {
            memcpy(t->name, name, len);
            t->name_len = (uint8_t)len;
        }
        if (!bm_json_int(bm_json_get(v, "color"), 0, 0xFFFFFF, &t->color)) t->color = -1;
    }
    m->count = (uint32_t)n;
    return (int64_t)n;
}

static void c_save(const ex_mixer *m, bm_json_out *o) {
    bm_json_begin_object(o);
    for (uint32_t i = 0; i < m->count; i++) {
        bm_json_key(o, "gain");
        bm_json_put_num(o, m->tracks[i].gain);
        bm_json_key(o, "name");
        bm_json_put_strn(o, m->tracks[i].name, m->tracks[i].name_len);
    }
    bm_json_end_object(o);
}

static int64_t c_apply(ex_mixer *m, const bm_ctl_msg *msg) {
    if (msg->type != BM_CTL_PARAM || msg->strip >= m->count || !bm_param_is_automatable((bm_param)msg->param)) return 0;
    m->tracks[msg->strip].gain = bm_db_to_gain(msg->value.f);
    m->automated++;
    if (!m->log) return 1;
    const uint8_t line[4] = { msg->param, (uint8_t)msg->strip, (uint8_t)m->automated, '\n' };
    const int rc = bm_file_pwrite(m->log, line, sizeof line, m->at);
    if (rc != 0) return rc;
    m->at += sizeof line;
    return 1;
}

/* ---------- */

static bool same_mixer(const ex_mixer *a, const ex_mixer *b) {
    bool same = a->count == b->count && a->automated == b->automated && a->at == b->at;
    for (int i = 0; i < BM_MAX_TRACKS; i++) {
        const ex_track *const x = &a->tracks[i], *const y = &b->tracks[i];
        same &= memcmp(&x->gain, &y->gain, 4) == 0 && memcmp(&x->pan, &y->pan, 4) == 0 && x->mute == y->mute && memcmp(x->name, y->name, 16) == 0 && x->name_len == y->name_len && x->color == y->color;
    }
    return same;
}

static bm_json *document(void) {
    static const char *const names[] = { "", "kick", "snare top", "exactly16letters", "seventeen letters", "\xc3\xa4" };
    bm_json *const root = make(OBJECT), *const tracks = make(rnd(12) ? ARRAY : NUMBER);
    if (rnd(20)) put(root, "tracks", tracks);
    else release(tracks);
    for (uint32_t i = rnd(12); i > 0 && root->len && tracks->kind == ARRAY; i--) {
        bm_json *const t = make(rnd(15) ? OBJECT : NUL);
        put(tracks, NULL, t);
        if (t->kind != OBJECT) continue;
        if (rnd(5)) put(t, "gain_db", number(rnd(10) ? (double)rnd(700) * 0.125 - 70 : 1e300 * 1e10));
        if (rnd(3)) put(t, "pan", rnd(9) ? number((double)rnd(100) * 0.25 - 12) : string("left"));
        if (rnd(3)) { bm_json *const b = make(BOOLEAN); b->b = rnd(2); put(t, "mute", b); }
        if (rnd(6)) put(t, "name", string(names[rnd(6)]));
        if (rnd(3)) put(t, "color", number(rnd(2) ? 0.5 + rnd(9) : (double)rnd(0x1FFFFFF)));
    }
    return root;
}

int main(void) {
    int64_t r = 0;
    for (int turn = 0; turn < 3000; turn++) {
        ex_mixer a, b;
        bm_file fa = { .fail_after = (int)rnd(12) }, fb = fa;
        memset(&a, 0x11, sizeof a);
        for (int i = 0; i < BM_MAX_TRACKS; i++) a.tracks[i].mute = false;
        a.count = a.automated = 0;
        a.at = 0;
        b = a;
        a.log = rnd(3) ? &fa : NULL;
        b.log = a.log ? &fb : NULL;
        bm_json *const root = document();
        CHECK(ok_fn_ex_load(&a, root, &r) == 0 && r == c_load(&b, root) && same_mixer(&a, &b));
        for (int k = 0; k < 10; k++) {
            bm_ctl_msg m;
            memset(&m, 0, sizeof m);
            m.type = rnd(5) ? BM_CTL_PARAM : 2, m.param = (uint8_t)rnd(6), m.strip = (uint16_t)rnd(9), m.value.f = (float)rnd(100) - 70.5f;
            CHECK(ok_fn_ex_apply(&a, &m, &r) == 0 && r == c_apply(&b, &m) && same_mixer(&a, &b) && fa.size == fb.size && memcmp(fa.data, fb.data, sizeof fa.data) == 0);
        }
        bm_json_out oa = { NULL, 0 }, ob = { NULL, 0 };
        CHECK(ok_fn_ex_save(&a, &oa) == 0);
        c_save(&b, &ob);
        CHECK(oa.len == ob.len && memcmp(oa.text, ob.text, oa.len) == 0);
        free(oa.text);
        free(ob.text);
        release(root);

        bm_file f = { .size = rnd(20), .most = 1 + rnd(14), .fail_after = rnd(4) ? 100 : (int)rnd(5) };
        for (size_t i = 0; i < f.size; i++) f.data[i] = (uint8_t)(i == 4 && rnd(6) ? 0x52 : rnd(256));
        uint8_t error[12];
        memset(error, 'z', sizeof error);
        const size_t there = f.size > 4 ? (f.size - 4 < 12 ? f.size - 4 : 12) : 0;
        const bool fails = (there == 12 ? (there + f.most - 1) / f.most : (there + f.most - 1) / f.most + 1) > (size_t)f.fail_after;
        CHECK(ok_fn_ex_check_header(&f, error, sizeof error, &r) == 0);
        if (fails) CHECK(r == BM_ERR_IO && memcmp(error, "input/outpu", 12) == 0);
        else CHECK(r == (there == 12 && f.data[4] == 0x52 ? (int64_t)(f.data[8] | (uint32_t)f.data[9] << 8 | (uint32_t)f.data[10] << 16 | (uint32_t)f.data[11] << 24) : -1) && error[0] == 'z');
        float db[33], gain[33];
        const int64_t n = rnd(34);
        for (int64_t i = 0; i < n; i++) db[i] = (float)rnd(900) * 0.1f - 70;
        CHECK(ok_fn_ex_gains(db, n, gain, n) == 0);
        for (int64_t i = 0; i < n; i++) { const float want = bm_db_to_gain(db[i]); CHECK(memcmp(&gain[i], &want, 4) == 0); }
    }
    ex_mixer m = { .count = 0 };
    CHECK(ok_fn_ex_load(&m, NULL, &r) == 8 && ok_fn_ex_save(&m, NULL) == 8 && ok_fn_ex_check_header(NULL, NULL, 0, &r) == 8);
    return failures != 0;
}
