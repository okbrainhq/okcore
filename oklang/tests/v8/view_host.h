/* The C side of view_host.ok, for views.py: a struct with const members, which its owner changes all the same. */
#ifndef VIEW_HOST_H
#define VIEW_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct vh_at {
    uint32_t k;
    float v[2];
};

typedef struct vh_desk {
    const uint32_t rate;
    const uint8_t slot;
    const bool on;
    uint32_t hidden;
    const float row[4];
    const struct vh_at at;
    const size_t seen;
    char name[12];
    size_t counts[3];
    void *raw;
    size_t raw_len;
} vh_desk;

#endif
