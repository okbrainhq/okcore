/* Calls the functions of v8app.ok, and has the host functions for them. Prints what is wrong. */
#include "v8app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct context {
    const int64_t *next; /* what v8_next gives */
    int64_t fail_at;     /* v8_note fails for this one */
    char log[200];
};

static int failed;
static void check(bool ok, const char *what) {
    if (!ok) { printf("wrong: %s\n", what); failed = 1; }
}

static struct context *context(ok_host *ctx) { return (struct context *)(void *)ctx; }

static void note(struct context *c, const char *s, int64_t n) {
    const size_t at = strlen(c->log);
    snprintf(c->log + at, sizeof c->log - at, "%s%lld ", s, (long long)n);
}

int ok_host_v8_note(ok_host *ctx, int64_t n) {
    note(context(ctx), "note ", n);
    return n == context(ctx)->fail_at ? -77 : 0; /* any status but 0 is a failure */
}

int ok_host_v8_say(ok_host *ctx, const char *t, const ok_rec_Pair *p, uint8_t *b, int64_t b_len) {
    note(context(ctx), t, p->f_x + p->f_y);
    if (b_len > 0) b[b_len - 1] = 99;
    return 0;
}

int ok_host_v8_next(ok_host *ctx, int64_t *out) {
    *out = *context(ctx)->next++;
    note(context(ctx), "next ", *out);
    return 0;
}

static void run(const int64_t *next, int64_t fail_at, int64_t size, int status, const char *log, const char *bytes) {
    struct context c = { next, fail_at, "" };
    uint8_t *b = calloc(1, (size_t)size + 1), *copy = malloc((size_t)size); /* of the exact size, for AddressSanitizer */
    char got[100] = "";
    if (!b || (size && !copy)) exit(2);
    if (size) memcpy(copy, b, (size_t)size);
    check(ok_fn_v8_run((ok_host *)(void *)&c, size ? copy : NULL, size) == status, "status of v8_run");
    for (int64_t i = 0; i < size; i++) snprintf(got + strlen(got), sizeof got - strlen(got), "%d ", copy[i]);
    if (strcmp(c.log, log) != 0) printf("log: %s\n", c.log);
    check(strcmp(c.log, log) == 0, "calls of v8_run");
    if (strcmp(got, bytes) != 0) printf("bytes: %s\n", got);
    check(strcmp(got, bytes) == 0, "bytes of v8_run");
    free(b);
    free(copy);
}

int main(void) {
    /* The types are exactly these. */
    int (*const nothing)(void) = ok_fn_v8_nothing, (*const only_return)(void) = ok_fn_v8_only_return;
    int (*const store)(uint8_t *, int64_t, int64_t, int64_t) = ok_fn_v8_store;
    int (*const v8_run)(ok_host *, uint8_t *, int64_t) = ok_fn_v8_run;
    int64_t out = 12345;
    uint8_t b[4] = { 1, 2, 3, 4 };
    check(v8_run != NULL, "a function");
    check(nothing() == 0 && only_return() == 0, "functions that do nothing");
    check(store(b, 4, 3, 255) == 0 && b[3] == 255, "v8_store");
    check(store(b, 4, 4, 255) == 3 && store(b, 4, -1, 255) == 3 && store(NULL, 0, 0, 0) == 3, "v8_store at a wrong index");
    check(store(b, 4, 0, 256) == 4 && store(b, 4, 0, -1) == 4 && b[0] == 1, "v8_store of a wrong value");

    run((const int64_t[]){ 2, 3, 0, 5, -1, 7 }, 0x7fffffff, 4, 0, "hello0 next 2 note 2 next 3 next 0 note 0 next 5 next -1 next 7 note 1000 ", "0 0 2 99 ");
    run((const int64_t[]){ 2, 0, -1, 7 }, 0, 4, 8, "hello0 next 2 note 2 next 0 note 0 ", "0 0 2 99 ");        /* the host function fails */
    run((const int64_t[]){ 2, 4, -1, 7 }, 1, 4, 3, "hello0 next 2 note 2 next 4 note 4 ", "0 0 2 99 ");        /* v8_store stops v8_run */
    run((const int64_t[]){ -1, 7 }, 1000, 0, 8, "hello0 next -1 next 7 note 1000 ", "");                       /* in the last statement */

    /* A break before the end of the buffer is the end of the loop, also if later passes were wrong. */
    uint8_t *f = malloc(20);
    if (!f) return 2;
    memset(f, 7, 20);
    f[12] = 9;
    check(ok_fn_v8_find(f, 20, 1000, 9, &out) == 0 && out == 12, "v8_find with an end that is too large");
    for (int i = 0; i < 20; i++) check(f[i] == (i < 12 ? 0 : i == 12 ? 9 : 7), "bytes of v8_find");
    check(ok_fn_v8_find(f, 20, 20, 9, &out) == 0 && out == 12, "v8_find");
    out = 12345;
    check(ok_fn_v8_find(f, 20, 21, 200, &out) == 3 && out == 12345, "v8_find without a result");
    for (int i = 0; i < 20; i++) check(f[i] == 0, "bytes of v8_find without a result");
    free(f);
    return failed;
}
