#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdint.h>

int c_fn_shrink(uint8_t *src, int64_t src_len,
                uint8_t *dst, int64_t dst_len,
                int64_t width, int64_t height,
                int64_t *out) {
    if (!out || src_len < 0 || dst_len < 0) {
        return 1;
    }
    if (width < 0 || width > 32768 || height < 0 || height > 32768) {
        *out = -1;
        return 0;
    }

    const int64_t out_w = width / 2;
    const int64_t out_h = height / 2;
    const int64_t expected_src = width * height * 3;
    const int64_t expected_dst = out_w * out_h * 3;

    if (src_len != expected_src || dst_len != expected_dst) {
        *out = -1;
        return 0;
    }
    if ((expected_src > 0 && !src) || (expected_dst > 0 && !dst)) {
        return 1;
    }

    const uint8_t * restrict s = src;
    uint8_t * restrict d = dst;
    const int64_t src_stride = width * 3;
    const int64_t dst_stride = out_w * 3;

    for (int64_t oy = 0; oy < out_h; oy++) {
        const uint8_t * restrict row0 = s + (oy * 2) * src_stride;
        const uint8_t * restrict row1 = row0 + src_stride;
        uint8_t * restrict drow = d + oy * dst_stride;

        for (int64_t ox = 0; ox < out_w; ox++) {
            const int64_t sx = ox * 6;
            const int64_t dx = ox * 3;
            uint32_t r = (uint32_t)row0[sx]     + (uint32_t)row0[sx + 3]
                       + (uint32_t)row1[sx]     + (uint32_t)row1[sx + 3] + 2u;
            uint32_t g = (uint32_t)row0[sx + 1] + (uint32_t)row0[sx + 4]
                       + (uint32_t)row1[sx + 1] + (uint32_t)row1[sx + 4] + 2u;
            uint32_t b = (uint32_t)row0[sx + 2] + (uint32_t)row0[sx + 5]
                       + (uint32_t)row1[sx + 2] + (uint32_t)row1[sx + 5] + 2u;
            drow[dx]     = (uint8_t)(r / 4u);
            drow[dx + 1] = (uint8_t)(g / 4u);
            drow[dx + 2] = (uint8_t)(b / 4u);
        }
    }

    *out = expected_dst;
    return 0;
}
