/* Runs view_host.ok. views.py builds it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "view_host.gen.h" /* 'ok header' of view_host.ok; it includes view_host.h */

static int failures;
#define CHECK(x) do { if (!(x)) { failures++; fprintf(stderr, "%d: %s\n", __LINE__, #x); } } while (0)

/* ---------- const members that change. A desk is always from malloc: C may not change an object that is defined with a const type, and this one is
 * not defined with any. Its owner writes bytes, as it does to give the members their first values. */

struct desk_host {
    vh_desk *desk;
    size_t seen; /* what the next tick stores */
    int ticks;
    /* and what vh_work gets and does */
    vh_desk *d;
    const vh_desk *see;
    const char *name;
    char *label;
    const void *bytes;
    void *raw;
    const size_t *counted;
    size_t *counts;
    int64_t name_len, label_len, bytes_len, raw_len, counted_len, counts_len;
    size_t count;
    int status;
};

static ok_host *host(struct desk_host *h) { return (ok_host *)(void *)h; }

static void set(vh_desk *d, size_t at, const void *value, size_t size) { memcpy((unsigned char *)d + at, value, size); }
#define SET(d, member, type, value) do { const type v_ = (value); set(d, offsetof(vh_desk, member), &v_, sizeof v_); } while (0)

static void change(struct desk_host *h, vh_desk *d) {
    h->ticks++;
    SET(d, rate, uint32_t, d->rate + 1);
    SET(d, slot, uint8_t, (uint8_t)(d->slot + 1));
    SET(d, on, bool, !d->on);
    SET(d, row[1], float, d->row[1] + 1);
    SET(d, at.k, uint32_t, d->at.k + 1);
    SET(d, at.v[1], float, d->at.v[1] + 1);
    SET(d, seen, size_t, h->seen);
}

int ok_host_vh_tick(ok_host *h, int64_t *out) {
    struct desk_host *const me = (struct desk_host *)(void *)h;
    change(me, me->desk);
    *out = 0;
    return 0;
}

int ok_host_vh_touch(ok_host *h, vh_desk *d) {
    change((struct desk_host *)(void *)h, d);
    return 0;
}

static vh_desk *new_desk(struct desk_host *h) {
    vh_desk *d = calloc(1, sizeof *d);
    if (!d) exit(2);
    *h = (struct desk_host){ .desk = d, .seen = 9 };
    SET(d, rate, uint32_t, 5);
    SET(d, slot, uint8_t, 1);
    SET(d, on, bool, true);
    const float row[4] = { 0.5f, 1, 2, 4 };
    set(d, offsetof(vh_desk, row), row, sizeof row);
    SET(d, at.k, uint32_t, 7);
    SET(d, at.v[1], float, 0.25f);
    SET(d, seen, size_t, 4);
    d->hidden = 0xA5A5A5A5u;
    return d;
}

static void const_members(void) {
    struct desk_host h;
    int64_t r = 0;
    float f = 0;
#define FRESH(call) (free(h.desk), new_desk(&h), (call))
    new_desk(&h);
    CHECK(FRESH(ok_fn_vh_two(host(&h), h.desk, &r)) == 0 && r == 5006 && h.ticks == 1);
    CHECK(FRESH(ok_fn_vh_sum(host(&h), h.desk, &r)) == 0 && r == 5006 && h.ticks == 1);
    CHECK(FRESH(ok_fn_vh_mut(host(&h), h.desk, &r)) == 0 && r == 5006 && h.ticks == 1);
    CHECK(FRESH(ok_fn_vh_inner(host(&h), h.desk, &r)) == 0 && r == 7008);
    CHECK(FRESH(ok_fn_vh_element(host(&h), h.desk, 1, &f)) == 0 && f == 102);
    CHECK(FRESH(ok_fn_vh_element(host(&h), h.desk, 2, &f)) == 0 && f == 202);
    CHECK(FRESH(ok_fn_vh_array(host(&h), h.desk, &f)) == 0 && f == 758.5f);
    CHECK(FRESH(ok_fn_vh_flag(host(&h), h.desk, &r)) == 0 && r == 2);
    const uint8_t x[3] = { 10, 20, 30 };
    CHECK(FRESH(ok_fn_vh_index(host(&h), h.desk, x, 3, &r)) == 0 && r == 20030);
    r = 77;
    CHECK(FRESH(ok_fn_vh_index(host(&h), h.desk, x, 2, &r)) == 3 && r == 77 && h.ticks == 1); /* it was an index, and is none any more */
    CHECK(FRESH(ok_fn_vh_size(host(&h), h.desk, &r)) == 0 && r == 5);
    r = 77;
    free(h.desk);
    new_desk(&h);
    h.seen = SIZE_MAX; /* now it is no Int */
    CHECK(ok_fn_vh_size(host(&h), h.desk, &r) == 4 && r == 77 && h.ticks == 1);
    float y[40];
    CHECK(FRESH(ok_fn_vh_loop(host(&h), h.desk, y, 40)) == 0 && h.ticks == 40);
    for (int i = 0; i < 40; i++) CHECK(y[i] == (float)(5 + i + i) + (0.25f + (float)i));
    CHECK(FRESH(ok_fn_vh_until(host(&h), h.desk, 25, &r)) == 0 && r == 20 && h.ticks == 20);
    CHECK(FRESH(ok_fn_vh_times(host(&h), h.desk, &r)) == 0 && r == 5010 && h.ticks == 5);
    CHECK(h.desk->hidden == 0xA5A5A5A5u);
    free(h.desk);
}

/* ---------- a host function with all that a view and the types of C give it */

int ok_host_vh_work(ok_host *ctx, vh_desk *d, const vh_desk *see, const char *name, int64_t name_len, char *label, int64_t label_len, const void *bytes, int64_t bytes_len,
                    void *raw, int64_t raw_len, const size_t *counted, int64_t counted_len, size_t *counts, int64_t counts_len, int64_t *out) {
    struct desk_host *const h = (struct desk_host *)(void *)ctx;
    h->d = d, h->see = see, h->name = name, h->label = label, h->bytes = bytes, h->raw = raw, h->counted = counted, h->counts = counts;
    h->name_len = name_len, h->label_len = label_len, h->bytes_len = bytes_len, h->raw_len = raw_len, h->counted_len = counted_len, h->counts_len = counts_len;
    change(h, d);
    if (label_len > 0) label[0] = (char)200;
    if (raw_len > 0) memset(raw, 0x40, (size_t)raw_len);
    if (counts_len > 0) counts[0] = h->count;
    *out = name_len + bytes_len;
    return h->status;
}

static void work(void) {
    /* The types are exactly these. */
    int (*const job)(ok_host *, struct vh_desk *, const char *, int64_t, float *, int64_t, size_t *, int64_t, int64_t, int64_t *) = ok_fn_vh_job;
    int (*const parts)(ok_host *, struct vh_desk *, float *, int64_t, size_t *, int64_t, int64_t, int64_t *) = ok_fn_vh_parts;
    struct desk_host h;
    vh_desk *d = new_desk(&h);
    int64_t r = 0;
    float x[5] = { 0 };
    size_t c[4] = { 1, 2, 3, 4 };
    char *raw = malloc(7); /* of the exact size, for AddressSanitizer */
    if (!raw) exit(2);
    memcpy(d->name, "abc", 4);
    d->counts[0] = 2;
    d->raw = raw;
    d->raw_len = 7;
    h.count = 3;
    /* 'a' is 97; the name has 5 chars and x[1..4] 12 bytes. The numbers from before the call are the old ones. */
    CHECK(job(host(&h), d, "hello", 5, x, 5, c, 4, 4, &r) == 0 && r == 97 * 1000000 + 2 * 1000 + 5 + (5 + 12) + 200 * 1000000 + 3 * 1000 + 6);
    CHECK(h.d == d && h.see == d && h.name_len == 5 && memcmp(h.name, "hello", 5) == 0 && h.label == d->name && h.label_len == 12 && h.bytes == x + 1 && h.bytes_len == 3 * (int64_t)sizeof(float));
    CHECK(h.raw == raw && h.raw_len == 7 && h.counted == c && h.counted_len == 4 && h.counts == d->counts && h.counts_len == 3);
    CHECK((unsigned char)d->name[0] == 200 && d->name[1] == 'b' && raw[0] == 0x40 && raw[6] == 0x40 && d->counts[0] == 3 && d->counts[1] == 0 && d->rate == 6 && d->hidden == 0xA5A5A5A5u);

    h.count = SIZE_MAX; /* what a host function stores is tested when it is read */
    r = 77;
    CHECK(job(host(&h), d, "hello", 5, x, 5, c, 4, 4, &r) == 4 && r == 77 && d->counts[0] == SIZE_MAX);
    d->counts[0] = 2;
    d->raw = NULL; /* nobody looks at the length then */
    d->raw_len = SIZE_MAX;
    h.count = 3;
    CHECK(job(host(&h), d, NULL, 0, x, 5, c, 4, 1, &r) == 0 && h.raw == NULL && h.raw_len == 0 && h.name_len == 0 && h.bytes_len == 0);
    h.ticks = 0;
    h.d = NULL;
    CHECK(job(host(&h), d, "hello", 5, x, 5, c, 4, 6, &r) == 3 && h.ticks == 0); /* x[1..6] of 5: the host is not called */
    d->raw = raw;
    CHECK(job(host(&h), d, "hello", 5, x, 5, c, 4, 4, &r) == 4 && h.ticks == 0); /* nor with a length that is no Int */
    d->raw_len = 7;
    h.status = -5; /* a failure of the host ends the program */
    r = 77;
    CHECK(job(host(&h), d, "hello", 5, x, 5, c, 4, 4, &r) == 8 && r == 77 && h.ticks == 1);
    h.status = 0;

    /* Slices, a float * as a void *, and size_t as bytes. */
    h.count = 11;
    CHECK(parts(host(&h), d, x, 5, c, 4, 4, &r) == 0 && r == 2 + 3 * (int64_t)sizeof(size_t) + 7);
    CHECK(h.name == d->name + 2 && h.name_len == 2 && h.label == d->name + 4 && h.label_len == 8 && h.bytes == d->counts && h.bytes_len == 3 * (int64_t)sizeof(size_t));
    CHECK(h.raw == x && h.raw_len == 5 * (int64_t)sizeof(float) && h.counted == d->counts + 1 && h.counted_len == 2 && h.counts == c && h.counts_len == 4 && c[0] == 11 && c[1] == 2);
    CHECK(x[4] > 3.0f && x[4] < 3.01f); /* four bytes 0x40 */
    CHECK(parts(host(&h), d, x, 5, c, 3, 4, &r) == 3);
    free(raw);
    free(d);
}

int main(void) {
    const_members();
    work();
    return failures != 0;
}
