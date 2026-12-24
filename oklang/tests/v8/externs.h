/* A C interface with the shapes and the names of BreadMix's (bm_json.h, bm_platform.h, bm_types.h, bm_ctl.h), for externs.ok and externs.c. */
#ifndef EXTERNS_H
#define EXTERNS_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BM_OK 0
#define BM_ERR_IO (-5)
#define BM_GAIN_MIN_DB (-60.0f)
#define BM_MAX_TRACKS 8
#define BM_CTL_PARAM 1

typedef enum bm_param { BM_PARAM_GAIN = 0, BM_PARAM_PAN, BM_PARAM_MUTE, BM_PARAM_SOLO, BM_PARAM_NAME } bm_param;

/* ---- JSON: all readers take and give const pointers */
typedef struct bm_json bm_json;
const bm_json *bm_json_get(const bm_json *v, const char *key);
size_t bm_json_len(const bm_json *v);
const bm_json *bm_json_at(const bm_json *v, size_t i);
double bm_json_num(const bm_json *v, double dflt);
bool bm_json_bool(const bm_json *v, bool dflt);
const char *bm_json_strn(const bm_json *v, size_t *len);
bool bm_json_int(const bm_json *v, int64_t lo, int64_t hi, int64_t *out);

typedef struct bm_json_out bm_json_out;
void bm_json_begin_object(bm_json_out *o);
void bm_json_end_object(bm_json_out *o);
void bm_json_key(bm_json_out *o, const char *key);
void bm_json_put_num(bm_json_out *o, double v);
void bm_json_put_strn(bm_json_out *o, const char *s, size_t len);

/* ---- files */
typedef struct bm_file bm_file;
int64_t bm_file_pread(bm_file *f, void *buf, size_t n, uint64_t offset);
int bm_file_pwrite(bm_file *f, const void *buf, size_t n, uint64_t offset);
const char *bm_strerror(int err);

/* ---- small functions in the header */
static inline float bm_db_to_gain(float db) { return db <= BM_GAIN_MIN_DB ? 0.0f : powf(10.0f, db * 0.05f); }
static inline bool bm_param_is_automatable(bm_param p) { return p == BM_PARAM_GAIN || p == BM_PARAM_PAN || p == BM_PARAM_MUTE || p == BM_PARAM_SOLO; }

/* ---- control messages */
typedef struct bm_ctl_msg {
    uint64_t frame;
    uint16_t type;
    uint8_t strip_kind;
    uint8_t param;
    uint16_t strip;
    uint8_t index;
    uint8_t origin;
    union { float f; int32_t i; uint32_t u; } value;
    uint32_t aux;
    union { void *ptr; uint64_t u64; } data;
} bm_ctl_msg;

/* ---- adapters: what cannot be bound as it is
 * A member of a union, as the bits of a number. */
static inline uint32_t ex_msg_bits(const bm_ctl_msg *m) { return m->value.u; }
/* A text that does not live for ever is copied. The number of its bytes, or -1 if v is no string or does not fit. */
int64_t ex_json_text(const bm_json *v, char *out, size_t size);

typedef struct ex_track {
    float gain, pan;
    bool mute;
    char name[16];
    uint8_t name_len;
    int64_t color;
} ex_track;

typedef struct ex_mixer ex_mixer; /* externs.ok defines it */

#ifdef __cplusplus
}
#endif
#endif
