#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdint.h>

int c_fn_mix(int16_t *a, int64_t a_len,
             int16_t *b, int64_t b_len,
             int16_t *dst, int64_t dst_len,
             int64_t *out) {
    if (!out || a_len < 0 || b_len < 0 || dst_len < 0) {
        return 1;
    }
    if (a_len != b_len || a_len != dst_len) {
        *out = -1;
        return 0;
    }
    if (a_len > 0 && (!a || !b || !dst)) {
        return 1;
    }

    const int16_t * restrict pa = a;
    const int16_t * restrict pb = b;
    int16_t * restrict pd = dst;

    for (int64_t i = 0; i < a_len; i++) {
        int32_t v = (3 * (int32_t)pa[i] + 2 * (int32_t)pb[i]) / 4;
        if (v > 32767) {
            v = 32767;
        } else if (v < -32768) {
            v = -32768;
        }
        pd[i] = (int16_t)v;
    }

    *out = a_len;
    return 0;
}
