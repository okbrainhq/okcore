/* The C side of views.ok, for views.py: what a mixer gives its callers, with the shapes of BreadMix's bm_ctl.h, bm_mixer.h, bm_meters.h, bm_model.h and
 * bm_ring.h. A header like any other: nothing in it knows of OkLang. */
#ifndef VIEWS_H
#define VIEWS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MX_TRACKS 6
#define MX_BUSES 2u
#define MX_OUTPUTS 3
#define MX_NAME_LEN 24
#define MX_MAX_TIMED 8u
#define MX_FRAME_NOW UINT64_MAX /* in a message: at the start of the next block */
#define MX_NO_GROUP 0xFFFFu

typedef float mx_sample;
typedef uint64_t mx_frames;
typedef enum mx_param { MX_PARAM_GAIN, MX_PARAM_MUTE, MX_PARAM_OUT, MX_PARAM_NAME } mx_param;
typedef enum mx_err { MX_OK = 0, MX_ERR_INVALID = -2, MX_ERR_FULL = -13 } mx_err;

/* One control message. */
typedef struct mx_msg {
    mx_frames frame;
    uint16_t type;
    uint8_t strip_kind;
    uint8_t param;
    uint16_t strip;
    uint8_t index;
    uint8_t origin;
    union {
        float f;
        int32_t i;
        uint32_t u;
    } value;
    uint32_t aux;
    union {
        void *ptr;
        uint64_t u64;
    } data;
} mx_msg;

typedef struct mx_config {
    uint32_t sample_rate;
    uint32_t block_frames;
} mx_config;

/* One block of work. NULL = not connected. */
typedef struct mx_io {
    mx_frames frame;
    uint32_t nframes;
    const mx_sample *track_in[MX_TRACKS][2];
    mx_sample *out_left;
    mx_sample *out_right;
    mx_sample *bus_out[MX_BUSES][MX_OUTPUTS][2];
} mx_io;

typedef struct mx_spectrum {
    bool ready;
    uint8_t level[2][5];
} mx_spectrum;

typedef struct mx_meters {
    mx_frames frame;
    mx_param last;      /* what the last message was about */
    uint32_t reserved;
    float track_in[MX_TRACKS][2];
    uint32_t clip[MX_TRACKS][2];
    double sum;
    mx_spectrum spectrum;
} mx_meters;

typedef struct mx_output {
    char device[MX_NAME_LEN]; /* "" = none; zero after the name */
    uint16_t left, right;
} mx_output;

typedef struct mx_track_model {
    const uint32_t id;
    char name[MX_NAME_LEN];
    float gain_db;
    bool mute;
    mx_output outputs[MX_OUTPUTS];
    struct {
        uint32_t address;
        float value;
    } extra[3];
} mx_track_model;

/* A part of a ring that can be read. */
typedef struct mx_span {
    const void *ptr;
    size_t len;
} mx_span;

typedef struct mx_mixer mx_mixer; /* defined in views.ok */

#ifdef __cplusplus
}
#endif
#endif
