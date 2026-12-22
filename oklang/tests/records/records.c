/* records.c - calls the functions of records.ok and shared.ok through their
 * generated headers, as a host program does. run.py builds and runs it. */
#include "records.h"
#include "shared.h"
#include "records.h" /* a second time: the guards */

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(x) \
    do { \
        if (!(x)) { \
            printf("records.c:%d: failed: %s\n", __LINE__, #x); \
            failures++; \
        } \
    } while (0)

/* The interface that hosts rely on. */
static int (*const p_choose)(const ok_rec_Edit *, ok_rec_Edit *) = ok_fn_choose;
static int (*const p_better)(const ok_rec_Edit *, const ok_rec_Edit *, ok_rec_Edit *) = ok_fn_better;
static int (*const p_rate)(const ok_rec_Edit *, int64_t, int64_t, ok_rec_Edit *) = ok_fn_rate;
static int (*const p_fill)(uint8_t *, int64_t, const ok_rec_Box *, int64_t, const ok_rec_Edit *, ok_rec_Edit *) = ok_fn_fill;
static int (*const p_ok)(const ok_rec_Box *, int64_t, bool *) = ok_fn_box_ok;
_Static_assert(sizeof((ok_rec_Edit *)0)->f_rating == sizeof(int64_t), "Int");
_Static_assert(sizeof((ok_rec_Edit *)0)->f_pick == sizeof(bool), "Bool");
_Static_assert(offsetof(ok_rec_Edit, f_rating) < offsetof(ok_rec_Edit, f_pick), "declaration order");

static bool is(ok_rec_Edit e, int64_t rating, bool pick) { return e.f_rating == rating && e.f_pick == pick; }

static void values(void) {
    const ok_rec_Edit three = { .f_rating = 3, .f_pick = false }, four = { .f_rating = 4, .f_pick = true };
    ok_rec_Edit out = { .f_rating = -1, .f_pick = false };
    int64_t n = 0;
    CHECK(p_choose(&three, &out) == 0 && is(out, 3, true));
    CHECK(is(three, 3, false));
    CHECK(ok_fn_same(&four, &out) == 0 && is(out, 4, true));
    CHECK(p_rate(&three, 1, 5, &out) == 0 && is(out, 4, false));
    CHECK(p_rate(&three, 9, 5, &out) == 0 && is(out, 5, true));
    CHECK(p_better(&three, &four, &out) == 0 && is(out, 4, true));
    CHECK(p_better(&four, &three, &out) == 0 && is(out, 4, true));
    CHECK(ok_fn_score(&four, &n) == 0 && n == 40);
    CHECK(ok_fn_score(&three, &n) == 0 && n == -3);
    CHECK(ok_fn_unpick(&four, &out) == 0 && is(out, 4, false));
    CHECK(ok_fn_shared_score(7, true, &n) == 0 && n == 7);
    out = three; /* the result can replace the argument */
    CHECK(p_rate(&out, 2, 5, &out) == 0 && is(out, 5, true));
    CHECK(p_better(&out, &out, &out) == 0 && is(out, 5, true));
    ok_rec_record r;
    CHECK(ok_fn_record(9, true, &r) == 0);
    CHECK(r.f_int == 10 && !r.f_record && r.f_len == -9 && r.f_f_int == 4 && !r.f_Edit);
}

static void traps(void) {
    ok_rec_Edit e = { .f_rating = 1, .f_pick = false }, out, before;
    memset(&out, 0x5a, sizeof out);
    memcpy(&before, &out, sizeof out);
    CHECK(ok_fn_trap(&e, 0, &out) == 1); /* the overflow comes first */
    e.f_rating = 0;
    CHECK(ok_fn_trap(&e, 0, &out) == 2);
    CHECK(ok_fn_trap_inside(&e, 0, &out) == 1);
    e.f_rating = INT64_MAX;
    CHECK(ok_fn_rate(&e, 1, 5, &out) == 1);
    e.f_rating = 1;
    CHECK(ok_fn_rate(&e, 1, -1, &out) == 7);
    CHECK(memcmp(&out, &before, sizeof out) == 0);
    CHECK(ok_fn_lazy(&e, 0, &out) == 0 && is(out, 1, false));
    CHECK(ok_fn_lazy(&e, 200, &out) == 0 && is(out, 0, true));
    out = before;
    CHECK(ok_fn_lazy(&e, 1, &out) == 1); /* 100 + the largest Int */
    CHECK(memcmp(&out, &before, sizeof out) == 0);
}

static void buffers(void) {
    uint8_t pixels[200];
    const ok_rec_Box box = { .f_left = 3, .f_top = 2, .f_width = 12, .f_height = 9, .f_stride = 16 };
    const ok_rec_Edit e = { .f_rating = 1, .f_pick = true };
    ok_rec_Edit out;
    bool ok = false;
    int64_t n = -1;
    memset(pixels, 1, sizeof pixels);
    CHECK(p_ok(&box, sizeof pixels, &ok) == 0 && ok);
    CHECK(p_fill(pixels, sizeof pixels, &box, 200, &e, &out) == 0 && is(out, 108, true));
    for (int i = 0; i < 200; i++) {
        const int x = i % 16, y = i / 16;
        CHECK(pixels[i] == (x >= 3 && x < 15 && y >= 2 && y < 11 ? 200 : 1));
    }
    /* Too short for the last row: status 3 at the exact element, what was written stays, no result. */
    memset(pixels, 1, sizeof pixels);
    memset(&out, 0x5a, sizeof out);
    const ok_rec_Edit before = out;
    CHECK(p_fill(pixels, 170, &box, 200, &e, &out) == 3);
    CHECK(memcmp(&out, &before, sizeof out) == 0);
    CHECK(pixels[169] == 200 && pixels[170] == 1);
    CHECK(p_fill(pixels, sizeof pixels, &box, 256, &e, &out) == 4 && memcmp(&out, &before, sizeof out) == 0);
    const ok_rec_Box negative = { .f_left = -40, .f_top = 2, .f_width = 12, .f_height = 9, .f_stride = 16 };
    CHECK(p_fill(pixels, sizeof pixels, &negative, 9, &e, &out) == 3 && pixels[0] == 1);

    for (int i = 0; i < 200; i++) pixels[i] = (uint8_t)i;
    ok_rec_Box steps = { .f_left = 5, .f_top = 0, .f_width = 200, .f_height = 0, .f_stride = 20 };
    CHECK(ok_fn_sum(pixels, 200, &steps, &n) == 0 && n == 950);
    CHECK(ok_fn_sum(pixels, 180, &steps, &n) == 3 && n == 950);
    steps.f_stride = 0;
    CHECK(ok_fn_sum(pixels, 200, &steps, &n) == 6 && n == 950);

    /* Overlap is not supported, but it must not defeat the index checks either. */
    union { ok_rec_Box box; uint8_t bytes[sizeof(ok_rec_Box)]; } u = { .box = { .f_width = (int64_t)sizeof(ok_rec_Box) } };
    CHECK(ok_fn_overwrite(u.bytes, sizeof u.bytes, &u.box, &n) == 0 && n == (int64_t)sizeof(ok_rec_Box));
}

int main(void) {
    values();
    traps();
    buffers();
    if (failures == 0) puts("records.c: ok");
    return failures != 0;
}
