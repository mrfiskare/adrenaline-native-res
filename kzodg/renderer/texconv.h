/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KZ_TEXCONV_H
#define KZ_TEXCONV_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    KZ_TEX_5650, KZ_TEX_5551, KZ_TEX_4444, KZ_TEX_8888,
    KZ_TEX_CLUT4, KZ_TEX_CLUT8, KZ_TEX_CLUT16, KZ_TEX_CLUT32,
    KZ_TEX_DXT1, KZ_TEX_DXT3, KZ_TEX_DXT5
};
enum { KZ_TEX_ARGUMENT = -1, KZ_TEX_FORMAT = -2, KZ_TEX_RANGE = -3,
       KZ_TEX_SIZE = -4, KZ_TEX_OVERLAP = -5 };

typedef struct KzTexLevel {
    uint16_t w, h, buffer_width; /* 0 width means GE default pitch */
    uint8_t format, swizzled;
    uint8_t expand_clut4, shift, mask; /* shift/mask affect CLUT16/32 only */
    uint16_t first_row, row_count;     /* 0 rows means no writes, not 'all' */
    uint32_t dst_bytes;               /* size of dst object (base of full level) */
} KzTexLevel;

/* Success: full pitched size (dst_pitch * h), even for a slice or dst == NULL.
 * Validate the requested row range and destination before writing. Leave all
 * other rows and row padding alone. Missing source bytes are zero, raw data
 * is little-endian. Packed odd-width P4 zeroes its unused final high nibble.
 * src/dst must not overlap. On errors no writes occur. dst==NULL is a query.
 * Define KZ_TEX_NEON on a little-endian ARM NEON compiler to enable its twins. */
int kz_tex_level(const KzTexLevel *t, const void *src, uint32_t src_bytes,
                 void *dst, uint32_t dst_pitch);
/* GE input footprint, including pitch padding; see source-extent notes. */
int kz_tex_source_bytes(const KzTexLevel *t);
int kz_tex_row_bytes(const KzTexLevel *t);

/* clut_format is PSP entry type 0..3. start is an ENTRY offset (GE field << 4).
 * rgba[i] = decode(clut[((i >> shift) & mask) | start]); missing entry -> zero.
 * For CLUT16/32 (already remapped indices) pass shift=0, mask=255 and the
 * original start. rgba needs entries writable uint32_t's (16 or 256); NULL
 * queries size. Use the checked variant if the destination size is dynamic. */
int kz_tex_palette(uint32_t clut_format, uint32_t shift, uint32_t mask,
                   uint32_t start, const void *clut, uint32_t clut_bytes,
                   uint32_t entries, uint32_t *rgba);
int kz_tex_palette_checked(uint32_t clut_format, uint32_t shift, uint32_t mask,
                   uint32_t start, const void *clut, uint32_t clut_bytes,
                   uint32_t entries, void *rgba, uint32_t rgba_bytes);

/* Seed-zero XXH64 fingerprint of exactly src_bytes raw source bytes, including
 * padding if passed. src may be NULL only if size is zero. Non-cryptographic;
 * equality is not proof of byte equality. Key converter metadata separately. */
uint64_t kz_tex_hash64(const void *src, uint32_t src_bytes);

#ifdef __cplusplus
}
#endif
#endif
