/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "texconv.h"
int kz_tex_fast(uint32_t w, uint32_t h, uint32_t buffer_width, uint32_t format, uint32_t swizzled, uint32_t shift, uint32_t mask,
                const void *src, uint32_t src_bytes, void *dst, uint32_t dst_pitch);
int kz_tex_fast(uint32_t w, uint32_t h, uint32_t buffer_width, uint32_t format, uint32_t swizzled, uint32_t shift, uint32_t mask,
                const void *src, uint32_t src_bytes, void *dst, uint32_t dst_pitch) {
    const KzTexLevel t = { .w = (uint16_t)w, .h = (uint16_t)h, .buffer_width = (uint16_t)buffer_width, .format = (uint8_t)format,
        .swizzled = (uint8_t)swizzled, .expand_clut4 = 1, .shift = (uint8_t)shift, .mask = (uint8_t)mask, .row_count = (uint16_t)h, .dst_bytes = dst_pitch * h };
    const int rc = kz_tex_level(&t, src, src_bytes, dst, dst_pitch);
    return rc < 0 ? rc : 0;
}
