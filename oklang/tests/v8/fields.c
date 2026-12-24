/* What C owes a running call (L23), with fields.ok. The host function at the end does all of it.
 *
 *   fields            what is allowed, and what is not but where the checks of OkLang still hold, since a field is read again each time
 *   fields moved N    moves memory of which a running function has a view, in three ways. Nothing in OkLang can see that. With AddressSanitizer
 *                     the program ends with a report; that is what the test wants.
 *
 * The store counts the calls that can reach it, as BreadMix does in its debug builds (A15): the thin C function around a call raises 'pins', and
 * who wants to move or free the memory asks for it. */
#include "fields.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { ok_st_Store s; int pins; } store; /* the state is the first member, so a pointer to one is a pointer to the other */
enum { NOTHING, WRITE, FAIL, RESIZE, SHRINK, SET_NULL, NEGATIVE, MOVE, AGAIN, AGAIN_TRAP, PRIVATE };

static store *second;     /* what a call from inside a call gets as well */
static int refused, moved, inner_status;
static char *text;        /* memory that no OkLang code can see */
static size_t text_len;
static int failed;

static void check(bool ok, const char *what) {
    if (!ok) { printf("wrong: %s\n", what); failed = 1; }
}

static store *create(int64_t n) {
    store *t = calloc(1, sizeof *t);
    float *mem = calloc((size_t)n, sizeof *mem);
    if (!t || !mem) exit(2);
    t->s.f_mem = mem;
    t->s.f_size = n;
    t->s.f_cfg.f_frames = (uint32_t)n;
    t->s.f_cfg.f_rate = 48;
    t->s.f_view = mem;
    return t;
}

/* The one place that moves memory. It says no while a call can reach it. */
static bool resize(store *t, int64_t n) {
    if (t->pins > 0) { refused++; return false; }
    float *mem = calloc((size_t)n, sizeof *mem);
    if (!mem) exit(2);
    memcpy(mem, t->s.f_mem, (size_t)(n < t->s.f_size ? n : t->s.f_size) * sizeof *mem);
    free(t->s.f_mem);
    t->s.f_mem = mem;
    t->s.f_view = mem;
    t->s.f_size = n;
    t->s.f_cfg.f_frames = (uint32_t)n;
    moved++;
    return true;
}

static void destroy(store *t) {
    check(t->pins == 0, "a store that is destroyed has no running call");
    free(t->s.f_mem);
    free(t);
}

/* Thin C functions around the calls. The pins go away in every case, also after a trap: that is the last thing they do. */
static int outer(ok_host *ctx, store *a, store *b, int64_t n, int64_t what, int64_t *out) {
    a->pins++;
    b->pins++;
    const int status = ok_fn_fd_outer(ctx, &a->s, &b->s, n, what, out);
    check(a->pins > 0 && b->pins > 0, "pinned until the call has returned");
    b->pins--;
    a->pins--;
    return status;
}
static int again(ok_host *ctx, store *a, int64_t i, int64_t what, int64_t *out) {
    a->pins++;
    const int status = ok_fn_fd_again(ctx, &a->s, i, what, out);
    a->pins--;
    return status;
}
static int trap(ok_host *ctx, store *a, int64_t what, int64_t *out) {
    a->pins++;
    const int status = ok_fn_fd_trap(ctx, &a->s, what, out);
    a->pins--;
    return status;
}

int ok_host_fd_c(ok_host *ctx, int64_t what, ok_st_Store *s, int64_t *out) {
    store *const t = (store *)(void *)s;
    *out = 7;
    switch (what) {
    case WRITE: /* contents may change */
        s->f_mem[1] = 20.0f;
        s->f_cfg.f_rate = 96;
        break;
    case FAIL: /* what was written before stays, and is still valid */
        s->f_mem[1] = 30.0f;
        return 1;
    case RESIZE: /* asks first, as it must: somebody has the memory */
        check(!resize(t, 2 * s->f_size), "resize says no while a call runs");
        break;
    case PRIVATE: /* nobody has a view of this */
        text = realloc(text, text_len += 1000);
        if (!text) exit(2);
        memset(text, 'x', text_len);
        break;
    /* None of these is allowed. */
    case SHRINK: s->f_size = 1; break;
    case SET_NULL: s->f_mem = NULL; break;
    case NEGATIVE: s->f_size = -5; break;
    case MOVE: {
        const int pins = t->pins;
        t->pins = 0;
        check(resize(t, s->f_size + 4), "moved");
        t->pins = pins;
        break;
    }
    case AGAIN: case AGAIN_TRAP: { /* a call from inside a call: the store of the outer one and another */
        int64_t r = 0;
        const int64_t n = what == AGAIN ? s->f_size : s->f_size + 1; /* a slice that is too long */
        inner_status = outer(ctx, second, t, what == AGAIN ? second->s.f_size : n + second->s.f_size, RESIZE, &r);
        check(second->pins == 0 && resize(second, second->s.f_size + 3), "what only the inner call had is free again after it"); /* L23.2 */
        check(t->pins > 0 && !resize(t, 100), "and what the outer call has is not");
        *out = r;
        break;
    }
    default: break;
    }
    return 0;
}

int ok_host_fd_c_list(ok_host *ctx, int64_t what, ok_st_List *l, int64_t *out) {
    (void)ctx;
    *out = l->f_count;
    if (what == WRITE) l->f_items[1].f_data[0] = 9.0f;
    if (what == MOVE) { /* not allowed: the caller has a view of the data of one of the items */
        for (int32_t i = 0; i < l->f_count; i++) {
            float *p = calloc((size_t)l->f_items[i].f_n, sizeof *p);
            if (!p) exit(2);
            free(l->f_items[i].f_data);
            l->f_items[i].f_data = p;
        }
    }
    return 0;
}

static ok_st_Item item(int32_t n) {
    ok_st_Item i = { .f_data = calloc((size_t)n, sizeof(float)), .f_n = n };
    if (!i.f_data) exit(2);
    return i;
}

int main(int argc, char **argv) {
    ok_host *const ctx = (ok_host *)(void *)&failed;
    int64_t r = 0;
    ok_st_Item items[2] = { item(4), item(4) };
    ok_st_List list = { .f_items = items, .f_count = 2 };

    if (argc == 3) { /* moved N */
        store *a = create(8);
        if (argv[2][0] == '1') r = outer(ctx, a, a, 8, MOVE, &r); /* a and b are the same store */
        if (argv[2][0] == '2') r = ok_fn_fd_items(ctx, &list, &list, 1, MOVE, &r); /* b.items[1] is a.items[1] */
        if (argv[2][0] == '3') { /* two owners that share memory: moving the one is moving the other */
            store *b = create(8);
            free(b->s.f_mem);
            b->s.f_mem = a->s.f_mem;
            r = outer(ctx, a, b, 8, MOVE, &r);
        }
        printf("not seen\n");
        return 0;
    }

    /* ---------- allowed */
    store *a = create(8), *b = create(5);
    second = b;
    check(outer(ctx, a, a, 8, NOTHING, &r) == 0 && r == 7008 && a->s.f_mem[0] == 1.0f && a->s.f_mem[7] == 2.0f, "one store as both arguments");
    check(outer(ctx, a, a, 6, RESIZE, &r) == 0 && r == 7006 && refused == 1 && moved == 0 && a->s.f_mem[5] == 2.0f, "a resize in a call is refused");
    check(outer(ctx, a, a, 8, PRIVATE, &r) == 0 && outer(ctx, a, b, 8, PRIVATE, &r) == 0 && text_len == 2000, "memory that OkLang has no view of can move");
    check(outer(ctx, a, a, 0, NOTHING, &r) == 3 && a->pins == 0, "an empty view has no first element");
    a->s.f_mem[1] = 5.0f;
    a->pins++;
    check(ok_fn_fd_order(ctx, &a->s, &r) == 0 && r == 48052103, "writes of C, in order");
    a->pins--;
    r = 77;
    check(outer(ctx, a, a, 8, FAIL, &r) == 8 && r == 77 && a->s.f_mem[1] == 30.0f && a->pins == 0, "C fails: the status is 8, and nothing is pinned any more");
    list.f_items[0].f_data[0] = 1.0f;
    check(ok_fn_fd_items(ctx, &list, &list, 1, WRITE, &r) == 0 && r == 2 && items[1].f_data[0] == 3.0f && items[1].f_data[3] == 3.0f && items[0].f_data[0] == 1.0f, "writes to the element that somebody has a view of");
    check(ok_fn_fd_items(ctx, &list, &list, 2, WRITE, &r) == 3, "an item beyond the last");

    /* A call in a call: the memory of the outer one is pinned until that has returned, whatever the inner one does. */
    refused = moved = 0;
    r = 0;
    check(outer(ctx, a, a, 8, AGAIN, &r) == 0 && inner_status == 0 && r == 7005008 && refused == 2 && moved == 1 && a->s.f_size == 8 && b->s.f_size == 8, "a call in a call");
    check(resize(a, 9) && resize(b, 5), "after the last call, everything can move");
    refused = moved = 0;
    r = 77;
    check(outer(ctx, a, a, 9, AGAIN_TRAP, &r) == 0 && inner_status == 3 && refused == 1 && moved == 1 && a->pins == 0 && b->pins == 0, "the inner call ends with a trap, and the outer one goes on");
    refused = moved = 0;
    r = 77;
    check(trap(ctx, a, AGAIN, &r) == 3 && r == 77 && inner_status == 0 && refused == 2 && a->pins == 0 && a->s.f_mem[0] == 6.0f && resize(a, 8), "a trap after a call in a call: the store before it stays, and cleaning up can free and move");

    /* ---------- not allowed, but no view was kept over the call: OkLang reads the field again, and its checks hold */
    check(again(ctx, a, 6, NOTHING, &r) == 0 && r == 7008 && a->s.f_mem[6] == 5.0f, "nothing changes");
    r = 77;
    check(again(ctx, a, 6, SHRINK, &r) == 3 && r == 77 && a->s.f_mem[6] == 4.0f, "a length that gets smaller");
    a->s.f_size = 8;
    float *const mem = a->s.f_mem;
    check(again(ctx, a, 6, SET_NULL, &r) == 0 && r == -1, "a pointer that is NULL now");
    a->s.f_mem = mem;
    check(again(ctx, a, 6, NEGATIVE, &r) == 0 && r == -2, "a length below 0 now");
    a->s.f_size = 8;
    check(again(ctx, a, 6, MOVE, &r) == 0 && r == 7012 && a->s.f_mem[6] == 5.0f, "memory that has moved");
    /* A view that a function already has keeps its length. This memory is still there, so nothing happens; no check would see it if it were not. */
    a->s.f_mem[11] = 0.0f;
    check(outer(ctx, a, a, 12, SHRINK, &r) == 0 && r == 7012 && a->s.f_mem[11] == 2.0f, "a view keeps its length");

    destroy(a);
    destroy(b);
    free(items[0].f_data);
    free(items[1].f_data);
    free(text);
    return failed;
}
