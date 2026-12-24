/* The C side of extern_host.ok, for externs.py: functions that write down what they get. */
#ifndef EXTERN_HOST_H
#define EXTERN_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct xh_file xh_file;       /* only extern_host.c knows what is in these */
typedef struct xh_node xh_node;       /* a pointer to const, wherever OkLang has one */
typedef struct xh_node xh_tree;       /* the same struct once more: for functions that change it */
typedef enum xh_kind { XH_NONE, XH_ONE, XH_MANY = 70000 } xh_kind; /* unsigned int for GCC and Clang */
typedef enum xh_error { XH_BAD = -7, XH_FINE = 0 } xh_error;       /* int */

typedef struct xh_desk {
    uint32_t count;
    float mem[8];
    xh_file *file;
    xh_file *spare;
    xh_file *const fixed;
    const xh_node *root;
    float *out;
    size_t frames;
} xh_desk;

/* What the last function got, and how many were called. */
struct xh_log {
    int entered;
    uint8_t u8; int8_t i8; uint16_t u16; int16_t i16; uint32_t u32; int32_t i32; uint64_t u64; int64_t i64;
    size_t size; char c; bool b; float f32; double f64;
    const char *text;
    const void *p, *q;
    size_t n, m;
    char order[16];
};
extern struct xh_log xh;

void xh_numbers(uint8_t a, int8_t b, uint16_t c, int16_t d, uint32_t e, int32_t f, uint64_t g, int64_t h, size_t i, char j, bool k, float l, double m, const char *n);
void xh_bytes(const void *in, size_t n, void *out, uint16_t m);
void xh_pair(const float *a, const float *b, int8_t n);
void xh_three(int64_t n, const float *a, float *b, const float *c, float by);
void xh_digest(uint8_t out[20], const char in[3]);
void xh_count8(const uint8_t *x, uint8_t n);
void xh_count32(const float *x, uint32_t n);
void xh_counti32(const float *x, int32_t n);
void xh_count64(const float *x, uint64_t n);
void xh_counti64(const float *x, int64_t n);
void xh_size(const float *x, size_t n);
void xh_order(uint8_t a, xh_file *f, const float *x, uint8_t n, const float *y, int8_t b);
void xh_two(const void *a, const void *b, size_t n);
void xh_nothing(void);

/* Each gives what is in 'give'. */
struct xh_give { uint64_t bits; double real; const char *text; xh_file *file; const xh_node *node; };
extern struct xh_give xh_give;
uint8_t xh_u8(void); int8_t xh_i8(void); uint16_t xh_u16(void); int16_t xh_i16(void); uint32_t xh_u32(void); int32_t xh_i32(void);
uint64_t xh_u64(void); int64_t xh_i64(void); size_t xh_a_size(void); char xh_char(void); bool xh_bool(void); float xh_f32(void); double xh_f64(void);
const char *xh_text(void);
xh_file *xh_open(void);
const xh_node *xh_find(void);
xh_kind xh_next(xh_kind kind);
xh_error xh_worse(xh_error error);

void xh_use(xh_file *f);
void xh_maybe(xh_file *f);
int32_t xh_look(const xh_node *n);
int32_t xh_grow(xh_tree *t);          /* changes what a const handle points to, too */
const xh_node *xh_view(xh_tree *t);   /* the reviewed way from the plain handle to the const one: C adds const by itself */
bool xh_same(const xh_node *a, const xh_node *b);

/* L23: what a function may do to what a running call has, and what it must not. */
int64_t xh_work(xh_desk *d, xh_file *f, int32_t what);

/* A macro with the name of a function, as many C libraries have; the function is called. */
int32_t xh_twice(int32_t x);
#define xh_twice(x) (999)
#endif
