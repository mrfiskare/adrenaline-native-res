/* SPDX-License-Identifier: GPL-3.0-or-later */
/* texconv.c behind kz_tex.h's names: both call their level KzTexLevel. */
#ifndef KZODG_TEXFAST_H
#define KZODG_TEXFAST_H
#include "kz_tex.h"
/* As kz_tex_level(), but fast, and what `src_bytes` lacks is zero. */
int kz_tex_fast(uint32_t w, uint32_t h, uint32_t buffer_width, uint32_t format, uint32_t swizzled, uint32_t shift, uint32_t mask,
                const void *src, uint32_t src_bytes, void *dst, uint32_t dst_pitch);
#endif
