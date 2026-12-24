/* Runs extern_host.ok: what C gets, what it gives, that it is not called when something is wrong, and what it may do meanwhile. externs.py builds it.
 *
 *   extern_host          all of it
 *   extern_host moved N  C code that breaks the promise of L23, which AddressSanitizer sees */
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "extern_host.gen.h" /* 'ok header' of extern_host.ok; it includes extern_host.h */

struct xh_file { int uses; char *grown; size_t size; };
struct xh_node { int32_t value; };
struct xh_log xh;
struct xh_give xh_give;

static int failures;
#define CHECK(x) do { if (!(x)) { failures++; fprintf(stderr, "%d: %s\n", __LINE__, #x); } } while (0)

/* ---------- the functions */

void xh_numbers(uint8_t a, int8_t b, uint16_t c, int16_t d, uint32_t e, int32_t f, uint64_t g, int64_t h, size_t i, char j, bool k, float l, double m, const char *n) {
    xh.entered++;
    xh.u8 = a, xh.i8 = b, xh.u16 = c, xh.i16 = d, xh.u32 = e, xh.i32 = f, xh.u64 = g, xh.i64 = h, xh.size = i, xh.c = j, xh.b = k, xh.f32 = l, xh.f64 = m, xh.text = n;
}
void xh_bytes(const void *in, size_t n, void *out, uint16_t m) {
    xh.entered++;
    xh.p = in, xh.n = n, xh.q = out, xh.m = m;
    if (n && m) memset(out, ((const uint8_t *)in)[n - 1], m); /* all that it was given, so AddressSanitizer sees a length that is wrong */
}
void xh_pair(const float *a, const float *b, int8_t n) { xh.entered++; xh.p = a, xh.q = b, xh.n = (size_t)n; }
void xh_three(int64_t n, const float *a, float *b, const float *c, float by) {
    xh.entered++;
    xh.i64 = n;
    for (int64_t i = 0; i < n; i++) b[i] = a[i] + c[i] * by;
}
void xh_digest(uint8_t out[20], const char in[3]) { xh.entered++; for (int i = 0; i < 20; i++) out[i] = (uint8_t)(in[i % 3] + i); }
void xh_count8(const uint8_t *x, uint8_t n) { xh.entered++; xh.p = x, xh.n = n; }
void xh_count32(const float *x, uint32_t n) { xh.entered++; xh.p = x, xh.n = n; }
void xh_counti32(const float *x, int32_t n) { xh.entered++; xh.p = x, xh.n = (size_t)n; }
void xh_count64(const float *x, uint64_t n) { xh.entered++; xh.p = x, xh.n = n; }
void xh_counti64(const float *x, int64_t n) { xh.entered++; xh.p = x, xh.n = (size_t)n; }
void xh_size(const float *x, size_t n) { xh.entered++; xh.p = x, xh.n = n; }
void xh_order(uint8_t a, xh_file *f, const float *x, uint8_t n, const float *y, int8_t b) { xh.entered++; xh.u8 = a, xh.p = x, xh.q = y, xh.n = n, xh.i8 = b; f->uses++; }
void xh_two(const void *a, const void *b, size_t n) { xh.entered++; xh.p = a, xh.q = b, xh.n = n; }
void xh_nothing(void) { xh.entered++; }

uint8_t xh_u8(void) { return (uint8_t)xh_give.bits; }
int8_t xh_i8(void) { return (int8_t)(int64_t)xh_give.bits; }
uint16_t xh_u16(void) { return (uint16_t)xh_give.bits; }
int16_t xh_i16(void) { return (int16_t)(int64_t)xh_give.bits; }
uint32_t xh_u32(void) { return (uint32_t)xh_give.bits; }
int32_t xh_i32(void) { return (int32_t)(int64_t)xh_give.bits; }
uint64_t xh_u64(void) { return xh_give.bits; }
int64_t xh_i64(void) { return (int64_t)xh_give.bits; }
size_t xh_a_size(void) { return (size_t)xh_give.bits; }
char xh_char(void) { return (char)(int64_t)xh_give.bits; }
bool xh_bool(void) { return xh_give.bits != 0; }
float xh_f32(void) { return (float)xh_give.real; }
double xh_f64(void) { return xh_give.real; }
const char *xh_text(void) { return xh_give.text; }
xh_file *xh_open(void) { return xh_give.file; }
const xh_node *xh_find(void) { return xh_give.node; }
xh_kind xh_next(xh_kind kind) { return kind == XH_NONE ? XH_ONE : XH_MANY; }
xh_error xh_worse(xh_error error) { return error == XH_FINE ? XH_BAD : XH_FINE; }

void xh_use(xh_file *f) { xh.entered++; f->uses++; }
void xh_maybe(xh_file *f) { xh.entered++; xh.p = f; }
int32_t xh_look(const xh_node *n) { return n->value; }
int32_t xh_grow(xh_tree *t) { return ++t->value; }
const xh_node *xh_view(xh_tree *t) { return t; }
bool xh_same(const xh_node *a, const xh_node *b) { return a == b; }
int32_t (xh_twice)(int32_t x) { return 2 * x; }

enum { NOTHING, WRITE, PRIVATE, AGAIN, AGAIN_TRAP, SHRINK, SET_NULL, MOVE, CLOSE };
static int inner_status;
static int64_t inner;

int64_t xh_work(xh_desk *d, xh_file *f, int32_t what) {
    xh.entered++;
    switch (what) {
    case WRITE: /* contents may change */
        d->mem[1] = 20.0f;
        d->count++;
        break;
    case PRIVATE: /* what is behind a handle is C's own business, and it can grow and move */
        f->grown = realloc(f->grown, f->size += 1000);
        if (!f->grown) exit(2);
        memset(f->grown, 'x', f->size);
        break;
    case AGAIN: inner_status = ok_fn_xo_inner(d, 3, &inner); break; /* a call from inside a call, with the same state */
    case AGAIN_TRAP: inner_status = ok_fn_xo_inner(d, 0, &inner); break;
    /* None of these is allowed. */
    case SHRINK: d->frames = 2; break;
    case SET_NULL: d->out = NULL; break;
    case MOVE: {
        float *p = calloc(d->frames, sizeof *p);
        if (!p) exit(2);
        free(d->out);
        d->out = p;
        break;
    }
    case CLOSE: free(f); break;
    default: break;
    }
    return 8;
}

/* ---------- arguments */

/* The call fails with this status; C is not entered, and nothing is stored. */
#define NOT_CALLED(status, ...) do { memset(&xh, 0, sizeof xh); const int e_ = (__VA_ARGS__); if (e_ != (status) || xh.entered) { failures++; fprintf(stderr, "%d: %s: %d, and C was called %d times\n", __LINE__, #__VA_ARGS__, e_, xh.entered); } } while (0)
#define CALLED(...) do { memset(&xh, 0, sizeof xh); const int e_ = (__VA_ARGS__); if (e_ != 0 || xh.entered != 1) { failures++; fprintf(stderr, "%d: %s: %d, and C was called %d times\n", __LINE__, #__VA_ARGS__, e_, xh.entered); } } while (0)

static void numbers(void) {
    const double nan = strtod("nan", NULL);
    CALLED(ok_fn_xo_numbers(255, -128, 65535, -32768, UINT32_MAX, INT32_MIN, -1, INT64_MIN, INT64_MAX, 200, true, 1.5f, nan, "text"));
    CHECK(xh.u8 == 255 && xh.i8 == -128 && xh.u16 == 65535 && xh.i16 == -32768 && xh.u32 == UINT32_MAX && xh.i32 == INT32_MIN && xh.u64 == UINT64_MAX && xh.i64 == INT64_MIN && xh.size == INT64_MAX);
    CHECK((unsigned char)xh.c == 200 && xh.b && xh.f32 == 1.5f && xh.f64 != xh.f64 && strcmp(xh.text, "text") == 0);
    CALLED(ok_fn_xo_numbers(0, 127, 0, 32767, 0, INT32_MAX, INT64_MIN, INT64_MAX, 0, 0, false, -0.0f, -1e300, ""));
    CHECK(xh.u8 == 0 && xh.i8 == 127 && xh.u16 == 0 && xh.i16 == 32767 && xh.u32 == 0 && xh.i32 == INT32_MAX && xh.u64 == UINT64_C(1) << 63 && xh.i64 == INT64_MAX && xh.size == 0 && xh.c == 0 && !xh.b && xh.f64 == -1e300);
    CALLED(ok_fn_xo_constants());
    CHECK(xh.u8 == 255 && xh.i8 == -128 && xh.u16 == 65535 && xh.i16 == -32768 && xh.u32 == UINT32_MAX && xh.i32 == INT32_MIN && xh.u64 == UINT64_MAX && xh.i64 == INT64_MIN && xh.size == INT64_MAX);
    CHECK((unsigned char)xh.c == 200 && xh.b && xh.f32 == 0.5f && xh.f64 == -0.25 && strcmp(xh.text, "a\"b") == 0);
    /* Each number one beyond each end of its type, and far beyond. */
    static const int64_t ends[10][2] = { { 0, 255 }, { -128, 127 }, { 0, 65535 }, { -32768, 32767 }, { 0, UINT32_MAX }, { INT32_MIN, INT32_MAX }, { INT64_MIN, INT64_MAX }, { INT64_MIN, INT64_MAX }, { 0, INT64_MAX }, { 0, 255 } };
    for (int k = 0; k < 10; k++)
        for (int i = 0; i < 4; i++) {
            int64_t v[10] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
            v[k] = i == 0 ? (ends[k][0] == INT64_MIN ? INT64_MIN : ends[k][0] - 1) : i == 1 ? (ends[k][1] == INT64_MAX ? INT64_MAX : ends[k][1] + 1) : i == 2 ? INT64_MIN : INT64_MAX;
            const bool fits = v[k] >= ends[k][0] && v[k] <= ends[k][1];
            memset(&xh, 0, sizeof xh);
            const int e = ok_fn_xo_numbers(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], true, 0, 0, "");
            if (e != (fits ? 0 : 4) || xh.entered != fits) { failures++; fprintf(stderr, "number %d with %lld: %d, C called %d times\n", k, (long long)v[k], e, xh.entered); }
        }
    int64_t r = 0;
    CHECK(ok_fn_xo_twice(21, &r) == 0 && r == 42);
}

static void buffers(void) {
    float x[5] = { 1, 2, 3, 4, 5 }, y[5] = { 10, 20, 30, 40, 50 };
    uint16_t w[3] = { 0, 0, 7 };
    uint8_t b[24] = { 0 }, s[3] = { 'a', 'b', 'c' };
    const float *const lie = x; /* of these lengths only the numbers are looked at */

    CALLED(ok_fn_xo_bytes(x, 5, 1, 4, w, 2));
    CHECK(xh.p == x + 1 && xh.n == 3 * sizeof *x && xh.q == w && xh.m == 4 && w[2] == 7 && w[0] == w[1] && w[0] == 0x4040);
    CALLED(ok_fn_xo_bytes(x, 5, 5, 5, w, 2));
    CHECK(xh.n == 0 && w[0] == 0x4040);
    CALLED(ok_fn_xo_bytes(NULL, 0, 0, 0, NULL, 0));
    CHECK(xh.p == NULL && xh.q == NULL && xh.n == 0 && xh.m == 0);
    NOT_CALLED(3, ok_fn_xo_bytes(x, 5, 1, 6, w, 2));
    NOT_CALLED(4, ok_fn_xo_bytes(x, 5, 1, 4, w, 32768)); /* 65536 bytes are no U16 */
    CALLED(ok_fn_xo_bytes(x, 5, 1, 1, w, 32767));
    CHECK(xh.m == 65534);
    CALLED(ok_fn_xo_text("name", b, 3));
    CHECK(xh.n == 4 && b[0] == 'e' && b[2] == 'e' && b[3] == 0);
    NOT_CALLED(1, ok_fn_xo_bytes(lie, INT64_MAX, 0, INT64_MAX, w, 2)); /* a number of bytes that is no Int */

    CALLED(ok_fn_xo_pair(x, 5, y, 3, 3));
    CHECK(xh.p == x && xh.q == y && xh.n == 3);
    NOT_CALLED(3, ok_fn_xo_pair(x, 5, y, 3, 4));
    NOT_CALLED(3, ok_fn_xo_pair(x, 5, y, 3, 2));
    CALLED(ok_fn_xo_pair(lie, 200, lie, 127, 127));
    CHECK(xh.n == 127);
    NOT_CALLED(4, ok_fn_xo_pair(lie, 200, lie, 128, 128));
    CALLED(ok_fn_xo_pair(NULL, 0, NULL, 0, 0));
    CALLED(ok_fn_xo_three(x, 5, x, 5, y, 5)); /* the first two are the same memory */
    CHECK(xh.i64 == 5 && x[0] == 21 && x[4] == 105);
    CALLED(ok_fn_xo_one(y, 5));
    CHECK(y[0] == 15 && y[4] == 75);
    NOT_CALLED(3, ok_fn_xo_three(x, 5, x, 5, y, 4));
    NOT_CALLED(3, ok_fn_xo_three(x, 4, x, 5, y, 5));
    NOT_CALLED(4, ok_fn_xo_three(x, -1, x, -1, y, -1));
    CHECK(x[0] == 21 && x[4] == 105);

    CALLED(ok_fn_xo_digest(b, 24, s, 3, 21));
    CHECK(b[0] == 'n' - 9 && b[1] == 'a' && b[20] == 'b' + 19 && b[21] == 0);
    CALLED(ok_fn_xo_digest(b, 24, s, 3, 24)); /* more than enough */
    NOT_CALLED(3, ok_fn_xo_digest(b, 24, s, 3, 20));
    NOT_CALLED(3, ok_fn_xo_digest(b, 24, s, 2, 21));
    NOT_CALLED(3, ok_fn_xo_digest(b, 24, s, -3, 21));
    int64_t r = 77;
    memset(&xh, 0, sizeof xh);
    CHECK(ok_fn_xo_arrays(&r) == 0 && xh.entered == 3 && r == 65 + 65 + 19);
    NOT_CALLED(3, ok_fn_xo_short());
    NOT_CALLED(3, ok_fn_xo_short_slice()); /* 16 elements, though the slice ends at 20 */
    NOT_CALLED(3, ok_fn_xo_two()); /* 8 elements each, but 32 and 8 bytes */
    CALLED(ok_fn_xo_two_same());
    CHECK(xh.n == 32);
    NOT_CALLED(3, ok_fn_xo_differ());
    CALLED(ok_fn_xo_most());
    CHECK(xh.n == 255);
    NOT_CALLED(4, ok_fn_xo_too_many());

    /* A number of elements at the ends of each type that it can have. */
#define ENDS(function, pointer, most) do { \
        CALLED(function(pointer, most)); CHECK(xh.p == pointer && xh.n == (size_t)(most)); \
        if ((most) != INT64_MAX) NOT_CALLED(4, function(pointer, (int64_t)((uint64_t)(most) + 1))); \
        NOT_CALLED(4, function(pointer, -1)); NOT_CALLED(4, function(pointer, INT64_MIN)); CALLED(function(NULL, 0)); CHECK(xh.p == NULL && xh.n == 0); } while (0)
    ENDS(ok_fn_xo_count8, s, 255);
    ENDS(ok_fn_xo_count32, lie, UINT32_MAX);
    ENDS(ok_fn_xo_counti32, lie, INT32_MAX);
    ENDS(ok_fn_xo_count64, lie, INT64_MAX);
    ENDS(ok_fn_xo_counti64, lie, INT64_MAX);
    ENDS(ok_fn_xo_size, lie, INT64_MAX);
    CALLED(ok_fn_xo_part(lie, INT64_MAX, UINT32_MAX));
    NOT_CALLED(4, ok_fn_xo_part(lie, INT64_MAX, (int64_t)UINT32_MAX + 1));
    NOT_CALLED(3, ok_fn_xo_part(lie, 4, 5));
}

static void order(void) {
    xh_file f = { 0 };
    float x[2] = { 0 };
    uint8_t log[8];
#define ORDER(...) (memset(log, 0, sizeof log), ok_fn_xo_order(log, 8, __VA_ARGS__))
    CALLED(ORDER(1, &f, x, 2, x, 1, 2));
    CHECK(memcmp(log, "\4\1\2\3\4\0\0\0", 8) == 0 && f.uses == 1 && xh.u8 == 1 && xh.i8 == 2 && xh.n == 1);
    /* Of two things that are wrong, the first parameter decides, and all arguments have been computed. */
#define WRONG(status, ...) do { NOT_CALLED(status, ORDER(__VA_ARGS__)); CHECK(memcmp(log, "\4\1\2\3\4\0\0\0", 8) == 0 && f.uses == 1); } while (0)
    WRONG(4, 256, NULL, x, 1, x, 256, 200);
    WRONG(8, 1, NULL, x, 1, x, 256, 200);
    WRONG(3, 1, &f, x, 1, x, 256, 200);
    WRONG(4, 1, &f, x, 2, x, 256, 1);
    WRONG(4, 1, &f, x, 2, x, 1, 200);
}

/* ---------- results */

static void results(void) {
    int64_t r = 0;
#define GIVES(function, given, status, want) do { xh_give.bits = (uint64_t)(given); r = 77; const int e_ = function(&r); if (e_ != (status) || r != (want)) { failures++; fprintf(stderr, "%d: %s with %s: %d, %lld\n", __LINE__, #function, #given, e_, (long long)r); } } while (0)
    GIVES(ok_fn_xo_u8, 255, 0, 255); GIVES(ok_fn_xo_i8, -128, 0, -128); GIVES(ok_fn_xo_u16, 65535, 0, 65535); GIVES(ok_fn_xo_i16, -32768, 0, -32768);
    GIVES(ok_fn_xo_u32, UINT32_MAX, 0, UINT32_MAX); GIVES(ok_fn_xo_i32, INT32_MIN, 0, INT32_MIN); GIVES(ok_fn_xo_u64, UINT64_MAX, 0, -1); GIVES(ok_fn_xo_u64, UINT64_C(1) << 63, 0, INT64_MIN);
    GIVES(ok_fn_xo_i64, INT64_MIN, 0, INT64_MIN); GIVES(ok_fn_xo_a_size, INT64_MAX, 0, INT64_MAX); GIVES(ok_fn_xo_a_size, UINT64_C(1) << 63, 4, 77); GIVES(ok_fn_xo_a_size, UINT64_MAX, 4, 77);
    GIVES(ok_fn_xo_char, 200, 0, 200); GIVES(ok_fn_xo_char, -1, 0, 255); GIVES(ok_fn_xo_char, 65, 0, 65);
    GIVES(ok_fn_xo_twelve, 200, 0, 200 - 56000);
    /* What is known about a result is the range of its type and no more: an index and a store are tested where that is not enough. */
    GIVES(ok_fn_xo_at_u8, 127, 0, 0); GIVES(ok_fn_xo_at_u8, 128, 3, 77); GIVES(ok_fn_xo_at_u8, 255, 3, 77); GIVES(ok_fn_xo_at_i8, 127, 0, 0); GIVES(ok_fn_xo_at_i8, -1, 3, 77); GIVES(ok_fn_xo_at_i8, -128, 3, 77);
    GIVES(ok_fn_xo_at_char, 128, 3, 77); GIVES(ok_fn_xo_at_u16, 32768, 3, 77); GIVES(ok_fn_xo_at_u16, 32767, 0, 0); GIVES(ok_fn_xo_at_i16, -1, 3, 77); GIVES(ok_fn_xo_at_i16, 32767, 0, 0);
    GIVES(ok_fn_xo_put_u32, INT32_MAX, 0, INT32_MAX); GIVES(ok_fn_xo_put_u32, UINT32_C(1) << 31, 4, 77); GIVES(ok_fn_xo_put_i32, 5, 0, 5); GIVES(ok_fn_xo_put_i32, -1, 4, 77);
    GIVES(ok_fn_xo_add_u64, 1, 0, 2); GIVES(ok_fn_xo_add_u64, INT64_MAX, 1, 77); GIVES(ok_fn_xo_add_i64, INT64_MAX, 1, 77); GIVES(ok_fn_xo_add_size, INT64_MAX, 1, 77);
    xh_give.bits = 3;
    CHECK(ok_fn_xo_drop_size() == 0);
    xh_give.bits = UINT64_MAX;
    CHECK(ok_fn_xo_drop_size() == 4);
    bool b = false;
    CHECK(ok_fn_xo_bool(&b) == 0 && b);
    xh_give.bits = 0;
    CHECK(ok_fn_xo_bool(&b) == 0 && !b);
    float f = 0;
    double d = 0;
    xh_give.real = -0.0;
    CHECK(ok_fn_xo_f64(&d) == 0 && 1 / d < 0 && ok_fn_xo_f32(&f) == 0 && 1 / f < 0);
    xh_give.real = strtod("nan", NULL);
    CHECK(ok_fn_xo_f64(&d) == 0 && d != d && ok_fn_xo_f32(&f) == 0 && f != f);
    xh_give.real = FLT_MAX;
    CHECK(ok_fn_xo_f32(&f) == 0 && f == FLT_MAX);

    const char *t = "old";
    xh_give.text = "a text";
    CHECK(ok_fn_xo_a_text(&t) == 0 && t == xh_give.text && ok_fn_xo_drop_text() == 0);
    xh_give.text = NULL;
    CHECK(ok_fn_xo_a_text(&t) == 8 && strcmp(t, "a text") == 0 && ok_fn_xo_drop_text() == 8);
    CHECK(ok_fn_xo_kinds(0, &r) == 0 && r == XH_MANY && ok_fn_xo_errors(0, &r) == 0 && r == XH_BAD && ok_fn_xo_errors(-7, &r) == 0 && r == XH_FINE);
}

/* ---------- handles */

static xh_desk *new_desk(xh_file *f, const xh_node *root) {
    xh_desk *d = calloc(1, sizeof *d);
    float *out = calloc(8, sizeof *out);
    if (!d || !out) exit(2);
    d->count = 5;
    d->file = d->spare = f;
    memcpy((void *)(uintptr_t)&d->fixed, &f, sizeof f); /* const for everybody else */
    d->root = root;
    d->out = out;
    d->frames = 8;
    d->mem[1] = 3;
    return d;
}

static void free_desk(xh_desk *d) {
    free(d->out);
    free(d);
}

static void handles(void) {
    xh_file f = { 0 };
    xh_tree t = { 4 };
    xh_desk *d = new_desk(&f, &t);
    int64_t r = 77;
    bool b = false;
    /* What C gives. */
    xh_give.file = &f;
    CALLED(ok_fn_xo_open());
    CHECK(f.uses == 1 && ok_fn_xo_drop_open() == 0);
    xh_give.file = NULL;
    NOT_CALLED(8, ok_fn_xo_open());
    CHECK(ok_fn_xo_drop_open() == 8);
    xh_give.node = NULL;
    CHECK(ok_fn_xo_find(&b) == 0 && b && ok_fn_xo_let(&r) == 8 && r == 77 && ok_fn_xo_found(&r) == 0 && r == -1);
    xh_give.node = &t;
    CHECK(ok_fn_xo_find(&b) == 0 && !b && ok_fn_xo_let(&r) == 0 && r == 4 && ok_fn_xo_found(&r) == 0 && r == 4);
    /* Parameters: at the entry, and before a call. */
    CALLED(ok_fn_xo_plain(&f)); CHECK(xh.p == &f);
    NOT_CALLED(8, ok_fn_xo_plain(NULL));
    CALLED(ok_fn_xo_nullable(&f)); CHECK(xh.p == &f);
    CALLED(ok_fn_xo_nullable(NULL)); CHECK(xh.p == NULL);
    CALLED(ok_fn_xo_needed(&f));
    NOT_CALLED(8, ok_fn_xo_needed(NULL));
    CALLED(ok_fn_xo_passed(&f));
    NOT_CALLED(8, ok_fn_xo_passed(NULL));
    CHECK(f.uses == 3 && ok_fn_xo_widened(&f, &b) == 0 && !b && ok_fn_xo_widened(NULL, &b) == 8);
    /* Fields. */
    CALLED(ok_fn_xo_field(d)); CALLED(ok_fn_xo_spare(d)); CALLED(ok_fn_xo_fixed(d)); CALLED(ok_fn_xo_field_to_any(d));
    CHECK(f.uses == 6 && xh.p == &f && ok_fn_xo_ask(d, &b) == 0 && !b);
    CHECK(ok_fn_xo_root(d, &r) == 0 && r == 44 && ok_fn_xo_same(&t, d, &b) == 0 && b);
    d->file = d->spare = NULL;
    d->root = NULL;
    NOT_CALLED(8, ok_fn_xo_field(d)); /* a plain handle in a field is tested when it is read: K3d-1 */
    NOT_CALLED(8, ok_fn_xo_field_to_any(d)); /* also where NULL would be fine */
    NOT_CALLED(8, ok_fn_xo_spare(d));
    CALLED(ok_fn_xo_spare_to_any(d)); CHECK(xh.p == NULL);
    r = 77;
    CHECK(ok_fn_xo_ask(d, &b) == 0 && b && ok_fn_xo_root(d, &r) == 8 && r == 77);
    free_desk(d);
    d = new_desk(NULL, &t);
    NOT_CALLED(8, ok_fn_xo_fixed(d));
    free_desk(d);
    /* What a const handle points to can change all the same: 'const' is about who has the handle. */
    CHECK(ok_fn_xo_tree(&t, &r) == 0 && r == 4005);
}

/* ---------- while a call runs: L23 */

static void running(void) {
    xh_file f = { 0 };
    xh_tree t = { 1 };
    xh_desk *d = new_desk(&f, &t);
    double v = 0;
    int64_t r = 0;
    CHECK(ok_fn_xo_seen(d, WRITE, &v) == 0 && v == 5032007 && f.uses == 1); /* 5, 3, 20 and 6 with 8 / 8 */
    CHECK(ok_fn_xo_sum(d, WRITE, &r) == 0 && r == 6007);
    CHECK(ok_fn_xo_seen(d, PRIVATE, &v) == 0 && v == 7000000 + 200000 + 1000 + 7 + 1 && ok_fn_xo_seen(d, PRIVATE, &v) == 0 && f.size == 2000 && f.grown[1999] == 'x');
    CHECK(ok_fn_xo_sum(d, AGAIN, &r) == 0 && r == 7010 && inner_status == 0 && inner == 10);
    CHECK(ok_fn_xo_sum(d, AGAIN_TRAP, &r) == 0 && r == 10010 && inner_status == 2 && inner == 10); /* the inner call stops, and the outer one goes on */
    float x[20];
    CHECK(ok_fn_xo_loop(d, x, 20) == 0 && x[0] == 10 && x[19] == 29 && d->count == 30);
    CHECK(ok_fn_xo_length(d, NOTHING, &r) == 0 && r == 8 && d->out[2] == 2 && ok_fn_xo_view(d, WRITE) == 0 && d->out[7] == 7);
    /* Not allowed. Where no view was kept over the call, the field is read again and the tests hold. */
    r = 77;
    CHECK(ok_fn_xo_length(d, SHRINK, &r) == 3 && r == 77);
    d->frames = 8;
    float *const out = d->out;
    CHECK(ok_fn_xo_length(d, SET_NULL, &r) == 3 && r == 77);
    d->out = out;
    CHECK(ok_fn_xo_length(d, MOVE, &r) == 0 && r == 8 && d->out[2] == 1);
    free(f.grown);
    free_desk(d);
}

int main(int argc, char **argv) {
    if (argc == 3) { /* moved N */
        xh_file *f = calloc(1, sizeof *f);
        xh_tree t = { 1 };
        double v = 0;
        xh_desk *d = new_desk(f, &t);
        if (argv[2][0] == '1') ok_fn_xo_view(d, MOVE); /* a buffer that somebody has a view of */
        if (argv[2][0] == '2') ok_fn_xo_seen(d, CLOSE, &v); /* a handle that somebody has */
        printf("not seen %g\n", v);
        return 0;
    }
    numbers();
    buffers();
    order();
    results();
    handles();
    running();
    CALLED(ok_fn_xo_constants());
    return failures != 0;
}
