/* Calls every function of v7app.ok and v7other.ok, and defines the host functions
 * that they declare. Prints what is wrong. With the argument "spin" it calls
 * v7_spin, which must still run when the timer ends the program with status 7. */
#include "v7app.h"
#include "v7other.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

struct context {
    int64_t log[64];
    int n;
    const uint8_t *bytes;   /* what v7_all has to get */
    int64_t nbytes;
    const int16_t *samples;
    int64_t nsamples;
    int depth;              /* of v7_call */
};

static int bad;
static void check(bool ok, int line, const char *what) {
    if (ok) return;
    printf("host.c:%d: %s\n", line, what);
    bad = 1;
}
#define CHECK(x) check((x), __LINE__, #x)

static ok_host *host(struct context *c) { return (ok_host *)(void *)c; }
static struct context *context(ok_host *h) { return (struct context *)(void *)h; }

static void add(struct context *c, int64_t value) {
    if (c->n < 64) c->log[c->n] = value;
    c->n++;
}

static bool logged(const struct context *c, int n, const int64_t *want) {
    return c->n == n && memcmp(c->log, want, (size_t)n * sizeof *want) == 0;
}
#define LOGGED(c, ...) CHECK(logged(&(c), (int)(sizeof (int64_t[]){ __VA_ARGS__ } / sizeof(int64_t)), (const int64_t[]){ __VA_ARGS__ }))

/* ---------- the host functions */

int ok_host_v7_log(ok_host *ctx, int64_t value, int64_t *ok_out) {
    add(context(ctx), value);
    *ok_out = value;
    return 0;
}

int ok_host_v7_flag(ok_host *ctx, bool value, bool *ok_out) {
    add(context(ctx), value ? -1 : -2);
    *ok_out = value;
    return 0;
}

int ok_host_v7_next(ok_host *ctx, const ok_rec_Item *after, ok_rec_Item *ok_out) {
    add(context(ctx), after->f_id);
    ok_out->f_id = after->f_id + 1;
    ok_out->f_last = ok_out->f_id == 6;
    return 0;
}

int ok_host_v7_all(ok_host *ctx, int64_t n, bool yes, const char *name, uint8_t *bytes, int64_t nbytes, int16_t *samples,
                   int64_t nsamples, int file, const ok_rec_Item *item, int64_t *ok_out) {
    struct context *c = context(ctx);
    CHECK(bytes == c->bytes && nbytes == c->nbytes && samples == c->samples && nsamples == c->nsamples && file == 42);
    if (nbytes > 0) bytes[0] = (uint8_t)(bytes[0] + 1);
    if (nsamples > 0) samples[nsamples - 1] = -32768;
    *ok_out = n * 100 + (yes ? 10 : 0) + (int64_t)strlen(name) + item->f_id * 10000 + (item->f_last ? 1000000 : 0);
    return 0;
}

/* Fails after it has changed everything that it can reach, *ok_out included. */
int ok_host_v7_fail(ok_host *ctx, int64_t status, uint8_t *bytes, int64_t nbytes, int64_t *ok_out) {
    add(context(ctx), status);
    if (nbytes > 1) bytes[1] = 22;
    *ok_out = 0;
    return (int)status;
}

int ok_host_v7_two(ok_host *ctx, ok_host *other, int64_t value, int64_t *ok_out) {
    add(context(ctx), value);
    add(context(other), -value);
    *ok_out = value;
    return 0;
}

int ok_host_v7_swap(ok_host *ctx, const ok_rec_Pair *pair, ok_rec_Pair *ok_out) {
    add(context(ctx), pair->f_x);
    *ok_out = (ok_rec_Pair){ .f_x = pair->f_y, .f_y = pair->f_x };
    return 0;
}

/* Registration: a table of functions with their types, by tag. Each call gets a
 * context of its own, and the depth is limited. */
typedef int callback(ok_host *ctx, int64_t value, int64_t *ok_out);
static callback *const callbacks[] = { ok_fn_v7_on_double, ok_fn_v7_on_error };
static uint8_t shared_bytes[8];

int ok_host_v7_call(ok_host *ctx, int64_t tag, int64_t value, int64_t *ok_out) {
    struct context *c = context(ctx), inner = { .depth = c->depth + 1 };
    if (tag == 3) { /* changes a buffer that the caller also has */
        shared_bytes[value] = (uint8_t)(shared_bytes[value] + value);
        *ok_out = 10;
        return 0;
    }
    if (tag < 0 || tag > 1 || inner.depth > 1) return -1;
    const int status = callbacks[tag](host(&inner), value, ok_out);
    CHECK(inner.n == 1 && inner.log[0] == value);
    return status;
}

/* ---------- the calls */

static void interface(void) {
    uint8_t bytes[4] = { 1, 2, 3, 4 };
    int16_t samples[3] = { 1, 2, 3 };
    struct context c = { .bytes = bytes, .nbytes = 4, .samples = samples, .nsamples = 3 }, d = { .n = 0 };
    const ok_rec_Item item = { .f_id = 3, .f_last = true };
    int64_t n = 0;
    CHECK(ok_fn_v7_pass(host(&c), 5, true, "four", bytes, 4, samples, 3, 42, &item, &n) == 0 && n == 1030514);
    CHECK(bytes[0] == 2 && samples[2] == -32768 && item.f_id == 3 && item.f_last);
    CHECK(ok_fn_v7_literals(host(&c), bytes, 4, samples, 3, 42, &n) == 0 && n == 90000 - 700 + 13);
    CHECK(ok_fn_v7_same_buffer(host(&c), bytes, 4, samples, 3, 42, &n) == 0 && n == 6000 + 1010110);
    c.bytes = NULL, c.nbytes = 0, c.samples = NULL, c.nsamples = 0;
    CHECK(ok_fn_v7_pass(host(&c), 0, false, "", NULL, 0, NULL, 0, 42, &item, &n) == 0 && n == 1030000);
    CHECK(ok_fn_v7_places(4, host(&d), host(&c), &n) == 0 && n == 9);
    LOGGED(c, 4, -5);
    LOGGED(d, -4, 5);

    /* The result can go where an argument was, and two programs share a type. */
    ok_rec_Pair pair = { .f_x = 1, .f_y = 2 };
    struct context e = { .n = 0 };
    CHECK(ok_fn_v7_first(host(&e), &pair, &pair) == 0 && pair.f_x == 2 && pair.f_y == 1);
    CHECK(ok_fn_v7_other(host(&e), &pair, &pair) == 0 && pair.f_x == 2 && pair.f_y == 3);
    LOGGED(e, 1, 2);
}

static void order(void) {
    for (int yes = 0; yes < 2; yes++) {
        struct context c = { .n = 0 };
        int64_t n = 0;
        CHECK(ok_fn_v7_order(host(&c), yes, &n) == 0 && n == 7000 + 500 + 15);
        if (yes) LOGGED(c, 1, 2, 3, -2, 5, 6, -1, 7, 7, 8);
        else LOGGED(c, 1, 2, 3, -1, -2, 5, 6, -1, 7, 7, 8);
    }
    struct context c = { .n = 0 };
    int64_t n = 5;
    CHECK(ok_fn_v7_unused(host(&c), &n) == 0 && n == 0);
    LOGGED(c, 1, 1, -1);
}

static void errors(void) {
    /* Any status of the C program, also one that OkLang uses itself, arrives as 8. */
    static const int statuses[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 255, 256, 65536, -1, INT32_MAX, INT32_MIN };
    for (size_t i = 0; i < sizeof statuses / sizeof *statuses; i++) {
        struct context c = { .n = 0 };
        uint8_t bytes[3] = { 0, 0, 0 };
        int64_t n = 77;
        bool b = true;
        ok_rec_Item item = { .f_id = 77, .f_last = true };
        CHECK(ok_fn_v7_deep(host(&c), bytes, 3, statuses[i], &n) == 8 && n == 77);
        CHECK(bytes[0] == 11 && bytes[1] == 22 && bytes[2] == 0); /* what was written stays, and nothing follows */
        CHECK(ok_fn_v7_middle(host(&c), bytes, 3, statuses[i], &b) == 8 && b);
        CHECK(ok_fn_v7_outer(host(&c), bytes, 3, statuses[i], &item) == 8 && item.f_id == 77 && item.f_last);
        CHECK(bytes[2] == 0);
        LOGGED(c, statuses[i], statuses[i], statuses[i]);
    }
    struct context c = { .n = 0 };
    uint8_t bytes[3] = { 0, 0, 0 };
    ok_rec_Item item;
    CHECK(ok_fn_v7_outer(host(&c), bytes, 3, 0, &item) == 0 && item.f_id == 0 && item.f_last && bytes[2] == 33);
    LOGGED(c, 0, 1);

    static const int own[] = { 0, 1, 2, 3, 4, 0, 6, 7 };
    for (int kind = 0; kind < 8; kind++) {
        struct context d = { .n = 0 };
        int64_t n = 77;
        CHECK(ok_fn_v7_own_error(host(&d), bytes, 3, kind, &n) == own[kind] && n == (own[kind] ? 77 : 100));
        CHECK(d.n == (kind == 4 || own[kind] == 0 ? 2 : 1) && d.log[0] == kind);
    }
}

static void loops(void) {
    struct context a = { .n = 0 }, b = { .n = 0 }, c = { .n = 0 }, d = { .n = 0 };
    int64_t n = 0;
    ok_rec_Sum sum;
    CHECK(ok_fn_v7_count(host(&a), 3, &n) == 0 && n == 3);
    LOGGED(a, 0, 1, 2, 3); /* the condition is evaluated before each pass, and once more */
    a.n = 0;
    CHECK(ok_fn_v7_count(host(&a), -5, &n) == 0 && n == 0);
    LOGGED(a, 0);
    CHECK(ok_fn_v7_never(host(&b), &n) == 0 && n == 0);
    LOGGED(b, -2);
    CHECK(ok_fn_v7_walk(host(&c), 2, &sum) == 0 && sum.f_count == 2 && sum.f_total == 3 && sum.f_stopped);
    LOGGED(c, -2, 0, -2, 1); /* the limit is tested first, so there is no fifth call */
    c.n = 0;
    CHECK(ok_fn_v7_walk(host(&c), 100, &sum) == 0 && sum.f_count == 5 && sum.f_total == 15 && !sum.f_stopped);
    CHECK(ok_fn_v7_nested(host(&d), 5, &n) == 0 && n == 5 && d.n == 10);
    d.n = 0;
    CHECK(ok_fn_app_main(host(&d), &n) == 0 && n == 5 && d.n == 6);
}

/* Loops with and without a valid range of indexes. */
static void indexes(void) {
    enum { SIZE = 24 };
    for (int64_t count = -1; count <= SIZE + 1; count++)
        for (int64_t from = -2; from <= 3; from++) {
            struct context c = { .n = 0 };
            uint8_t bytes[SIZE], want[SIZE];
            int64_t n = 77, total = 0;
            int status = 0;
            for (int i = 0; i < SIZE; i++) want[i] = bytes[i] = (uint8_t)(i % 5);
            for (int64_t i = 0; i < count && status == 0; i++) {
                if (from + i < 0 || from + i >= SIZE) status = 3;
                for (int k = 0; status == 0 && k < 3 && want[from + i] > 0; k++) total += --want[from + i] * k;
            }
            CHECK(ok_fn_v7_runs(host(&c), bytes, SIZE, count, from, &n) == status && n == (status ? 77 : total));
            CHECK(memcmp(bytes, want, SIZE) == 0);
        }
    for (int64_t count = 0; count <= SIZE; count++) {
        struct context c = { .n = 0 };
        uint8_t bytes[SIZE] = { 0 }, want[SIZE] = { 0 };
        int64_t n = 77;
        const int status = 2 * (count - 1) >= SIZE ? 3 : 0;
        for (int i = 0; i < count && 2 * i < SIZE; i++) want[2 * i] = (uint8_t)i;
        CHECK(ok_fn_v7_moving(host(&c), bytes, SIZE, count, &n) == status && n == (status ? 77 : count > 0 ? 2 * (count - 1) : 0));
        CHECK(memcmp(bytes, want, SIZE) == 0);
    }
    for (int width = 9; width <= 100; width++) {
        struct context c = { .n = 0 };
        uint8_t bytes[104] = { 0 };
        int64_t n = 77;
        const int end = (99 / width + 1) * width, status = end > 104 ? 3 : 0;
        CHECK(ok_fn_v7_windows(host(&c), bytes, 104, width, &n) == status && n == (status ? 77 : end));
        CHECK(c.n == end / width + (status ? 0 : 1));
        for (int i = 0; i < 104; i++) CHECK(bytes[i] == (status != 0 || i < end ? 1 : 0));
    }
    struct context c = { .n = 0 };
    int64_t n = 0;
    CHECK(ok_fn_v7_reread(host(&c), shared_bytes, 8, &n) == 0 && n == 10 * (0 + 1 + 2 + 3 + 4 + 5 + 6 + 7));

    static const int64_t ints[] = { INT64_MIN, -1, 0, 2, 3, 255, 256, INT64_C(4294967296), INT64_C(4294967298), INT64_MAX };
    for (size_t i = 0; i < 10; i++)
        for (size_t k = 0; k < 10; k++) {
            uint8_t bytes[3] = { 9, 9, 9 };
            const int status = ints[i] < 0 || ints[i] > 2 ? 3 : ints[k] < 0 || ints[k] > 255 ? 4 : 0;
            struct context d = { .n = 0 };
            n = 77;
            CHECK(ok_fn_v7_store(host(&d), bytes, 3, ints[i], ints[k], &n) == status && n == (status ? 77 : ints[k]));
            LOGGED(d, ints[i], ints[k]);
            CHECK(status == 0 || (bytes[0] == 9 && bytes[1] == 9 && bytes[2] == 9));
        }
}

static void reentry(void) {
    struct context c = { .n = 0 };
    int64_t n = 77;
    CHECK(ok_fn_v7_callbacks(host(&c), 0, 21, &n) == 0 && n == 41);
    LOGGED(c, -1);
    c.n = 0, n = 77;
    CHECK(ok_fn_v7_callbacks(host(&c), 1, 21, &n) == 8 && n == 77); /* 2 in the callback */
    CHECK(ok_fn_v7_callbacks(host(&c), 2, 21, &n) == 8 && n == 77); /* no such tag */
    c.depth = 1;
    CHECK(ok_fn_v7_callbacks(host(&c), 0, 21, &n) == 8 && n == 77 && c.n == 0);

    uint8_t bytes[10];
    CHECK(ok_fn_v7_fill(host(&c), bytes, 10, 250, &n) == 0 && n == 10 && bytes[0] == 250 && bytes[5] == 255 && bytes[9] == 255);
}

static void on_alarm(int number) {
    (void)number;
    _exit(7);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "spin") == 0) {
        struct context c = { .n = 0 };
        int64_t n;
        signal(SIGALRM, on_alarm);
        alarm(1);
        return ok_fn_v7_spin(host(&c), &n);
    }
    interface();
    order();
    errors();
    loops();
    indexes();
    reentry();
    return bad;
}
