/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PSP textures as GXM takes them: linear, a palette as 32 bit colors. Simple
 * and correct first; a faster one can take its place behind the same calls. */
#ifndef KZODG_TEX_H
#define KZODG_TEX_H
#include <stdint.h>
#include <string.h>

enum { KZ_T_5650, KZ_T_5551, KZ_T_4444, KZ_T_8888, KZ_T_P4, KZ_T_P8, KZ_T_P16, KZ_T_P32, KZ_T_DXT1, KZ_T_DXT3, KZ_T_DXT5 };
enum { KZ_OUT_5650, KZ_OUT_5551, KZ_OUT_4444, KZ_OUT_8888, KZ_OUT_P8 };

typedef struct {
    uint16_t w, h, buffer_width; /* in texels */
    uint8_t format, swizzled;
    uint8_t shift, mask;         /* P16 and P32 only: which bits are the index */
} KzTexLevel;

static inline uint32_t kz_tex_bits(uint32_t format) {
    static const uint8_t bits[11] = { 16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8 };
    return format < 11u ? bits[format] : 0u;
}
static inline uint32_t kz_tex_out(uint32_t format) { return format <= 3u ? format : format <= 7u ? KZ_OUT_P8 : KZ_OUT_8888; }
static inline uint32_t kz_tex_out_bytes(uint32_t format) { return format <= 2u ? 2u : format == 3u || format >= 8u ? 4u : 1u; }

/* Bytes the GE reads for this level. */
static inline uint32_t kz_tex_source_bytes(const KzTexLevel *t) {
    const uint32_t bits = kz_tex_bits(t->format);
    if (t->format >= KZ_T_DXT1) return (t->buffer_width + 3u) / 4u * ((t->h + 3u) / 4u) * (t->format == KZ_T_DXT1 ? 8u : 16u);
    const uint32_t row = t->buffer_width * bits / 8u;
    if (t->swizzled) return (row < 16u ? 16u : row) * ((t->h + 7u) & ~7u);
    return row * (t->h - 1u) + (t->w * bits + 7u) / 8u;
}

/* The GPU's own order of texels: y and x take turns bit by bit, from y's lowest on, as far as both
 * have bits; the rest of the longer side is on top. Texels next to each other stay close in memory,
 * whichever way a triangle turns, so fewer of them are read more than once. */
static inline uint32_t kz_spread(uint32_t v) { v = (v | v << 8) & 0x00ff00ffu; v = (v | v << 4) & 0x0f0f0f0fu; v = (v | v << 2) & 0x33333333u; return (v | v << 1) & 0x55555555u; }
static inline uint32_t kz_gather(uint32_t v) { v &= 0x55555555u; v = (v | v >> 1) & 0x33333333u; v = (v | v >> 2) & 0x0f0f0f0fu; v = (v | v >> 4) & 0x00ff00ffu; return (v | v >> 8) & 0xffffu; }
/* `each`: 1, 2 or 4 bytes; `pitch`: of `from`, in bytes. `to` is written in order, once. */
static inline void kz_tex_turn(const uint8_t *from, uint32_t pitch, uint32_t w, uint32_t h, uint32_t each, uint8_t *to) {
    const uint32_t least = w < h ? w : h, area = least * least;
    if (least < 8u) {
        for (uint32_t i = 0; i < w * h; ++i) {
            const uint32_t more = i / area * least, x = kz_gather(i % area >> 1) + (w > h ? more : 0u), y = kz_gather(i % area) + (w > h ? 0u : more);
            memcpy(to + i * each, from + y * pitch + x * each, each);
        }
        return;
    }
    uint32_t place[64], piece[64];
    for (uint32_t k = 0; k < 64u; ++k) place[k] = kz_gather(k) * pitch + kz_gather(k >> 1) * each;
    for (uint32_t i = 0; i < w * h; i += 64u, to += 64u * each) {
        const uint32_t more = i / area * least, x = kz_gather(i % area >> 1) + (w > h ? more : 0u), y = kz_gather(i % area) + (w > h ? 0u : more);
        const uint8_t *const s = from + y * pitch + x * each;
        if (each == 1u) for (uint32_t k = 0; k < 64u; ++k) ((uint8_t *)piece)[k] = s[place[k]];
        else if (each == 2u) for (uint32_t k = 0; k < 64u; ++k) memcpy((uint8_t *)piece + 2u * k, s + place[k], 2);
        else for (uint32_t k = 0; k < 64u; ++k) memcpy(&piece[k], s + place[k], 4);
        memcpy(to, piece, 64u * each);
    }
}

static inline uint32_t kz_565(uint32_t c) {
    const uint32_t r = c & 31u, g = c >> 5 & 63u, b = c >> 11 & 31u;
    return (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2) << 16 | 0xff000000u;
}
static inline uint32_t kz_5551(uint32_t c) {
    const uint32_t r = c & 31u, g = c >> 5 & 31u, b = c >> 10 & 31u;
    return (r << 3 | r >> 2) | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2) << 16 | (c >> 15 & 1u) * 0xff000000u;
}
static inline uint32_t kz_4444(uint32_t c) {
    return ((c & 15u) | (c >> 4 & 15u) << 8 | (c >> 8 & 15u) << 16 | (c >> 12 & 15u) << 24) * 17u;
}

/* One 4x4 block. The GE keeps the index bits before the colors, and the
 * alpha of DXT3 and DXT5 after both. */
static inline void kz_dxt_block(uint32_t format, const uint8_t *s, uint32_t out[16]) {
    uint32_t lines; uint16_t c0, c1;
    memcpy(&lines, s, 4); memcpy(&c0, s + 4, 2); memcpy(&c1, s + 6, 2);
    uint32_t col[4][3];
    const uint16_t cc[2] = { c0, c1 };
    /* DXT colors are 565 with red on top. */
    for (int i = 0; i < 2; ++i) {
        const uint32_t r = cc[i] >> 11 & 31u, g = cc[i] >> 5 & 63u, b = cc[i] & 31u;
        col[i][0] = r << 3; col[i][1] = g << 2; col[i][2] = b << 3;
    }
    const int four = c0 > c1; /* for DXT3 and DXT5 too */
    for (int k = 0; k < 3; ++k) {
        col[2][k] = four ? (col[0][k] * 2u + col[1][k]) / 3u : (col[0][k] + col[1][k]) / 2u;
        col[3][k] = four ? (col[0][k] + col[1][k] * 2u) / 3u : 0u;
    }
    uint64_t abits = 0;
    uint32_t al[8] = { 0 };
    if (format == KZ_T_DXT3) memcpy(&abits, s + 8, 8);
    if (format == KZ_T_DXT5) {
        uint32_t lo; uint16_t hi;
        memcpy(&lo, s + 8, 4); memcpy(&hi, s + 12, 2);
        abits = lo | (uint64_t)hi << 32;
        al[0] = s[14]; al[1] = s[15];
        for (uint32_t i = 2; i < 8u; ++i)
            al[i] = al[0] > al[1] ? (al[0] * (8u - i) + al[1] * (i - 1u)) / 7u : i < 6u ? (al[0] * (6u - i) + al[1] * (i - 1u)) / 5u : i == 6u ? 0u : 255u;
    }
    for (uint32_t i = 0; i < 16u; ++i) {
        const uint32_t n = lines >> (2u * i) & 3u;
        const uint32_t a = format == KZ_T_DXT1 ? (n == 3u && !four ? 0u : 255u)
            : format == KZ_T_DXT3 ? (uint32_t)(abits >> (4u * i) & 15u) << 4 : al[abits >> (3u * i) & 7u];
        out[i] = col[n][0] | col[n][1] << 8 | col[n][2] << 16 | a << 24;
    }
}

/* A DXT texture as GXM reads one itself: the same blocks with their parts the other way round, in
 * the GPU's order. Quarter the memory or less, and no color to work out; but GXM spreads the colors
 * up to 255 where the GE stops at 248. `s` holds `bytes`, what lies past them is zero. Only the GE's
 * DXT3 and DXT5 have blocks of two colors, their middle and black: those get what is nearest. */
static inline uint32_t kz_565_sum(uint32_t c) { return (c >> 11 & 31u) * 2u + (c >> 5 & 63u) * 2u + (c & 31u); } /* about how bright, 0 to 219 */
static inline void kz_tex_blocks(const KzTexLevel *t, const uint8_t *s, uint32_t bytes, uint8_t *to) {
    const uint32_t w = (uint32_t)t->w / 4u, h = (uint32_t)t->h / 4u, least = w < h ? w : h, area = least * least;
    const uint32_t size = t->format == KZ_T_DXT1 ? 8u : 16u, across = (t->buffer_width + 3u) / 4u;
    for (uint32_t i = 0, more = 0, part = 0; i < w * h; ++i, to += size) {
        if (part == area) { part = 0; more += least; }
        const uint32_t x = kz_gather(part >> 1) + (w > h ? more : 0u), y = kz_gather(part) + (w > h ? 0u : more), at = (y * across + x) * size;
        uint32_t b[4] = { 0 }, out[4];
        ++part;
        if (at + size <= bytes) memcpy(b, s + at, size);
        uint32_t lines = b[0], colors = b[1];
        if (size == 8u) { out[0] = colors; out[1] = lines; memcpy(to, out, 8); continue; }
        if ((colors & 0xffffu) <= colors >> 16) {
            const uint32_t c0 = colors & 0xffffu, c1 = colors >> 16;
            if (lines & lines >> 1 & 0x55555555u) { /* black is one end, the brighter color the other */
                const uint32_t b0 = kz_565_sum(c0), b1 = kz_565_sum(c1), most = b0 > b1 ? b0 : b1, is[3] = { b0, b1, (b0 + b1) / 2u };
                uint32_t to_line[4] = { 0, 0, 0, 1 }, was = lines;
                /* 6 * is / most, rounded to 6, 4, 2 or 0: the end, two thirds, one third, black */
                for (uint32_t k = 0; k < 3u; ++k) to_line[k] = 6u * is[k] >= 5u * most ? 0u : 6u * is[k] >= 3u * most ? 2u : 6u * is[k] >= most ? 3u : 1u;
                colors = b0 > b1 ? c0 : c1;
                lines = 0;
                for (uint32_t k = 0; k < 32u; k += 2u, was >>= 2) lines |= to_line[was & 3u] << k;
            } else {
                colors = c1 | c0 << 16; /* the middle becomes a third */
                lines ^= ~(lines >> 1) & 0x55555555u;
            }
        }
        if (t->format == KZ_T_DXT3) { out[0] = b[2]; out[1] = b[3]; }
        else { out[0] = b[3] >> 16 | b[2] << 16; out[1] = b[2] >> 16 | b[3] << 16; }
        out[2] = colors; out[3] = lines;
        memcpy(to, out, 16);
    }
}

/* Writes the level's rows, `dst_pitch` bytes apart. 0, or negative. */
static inline int kz_tex_level(const KzTexLevel *t, const void *src, uint32_t src_bytes, void *dst, uint32_t dst_pitch) {
    const uint8_t *s = src;
    uint8_t *d = dst;
    const uint32_t bits = kz_tex_bits(t->format), out = kz_tex_out_bytes(t->format);
    if (!bits || !t->w || !t->h || dst_pitch < t->w * out) return -1;
    if (src_bytes < kz_tex_source_bytes(t)) return -2;
    if (t->format >= KZ_T_DXT1) {
        const uint32_t size = t->format == KZ_T_DXT1 ? 8u : 16u, across = (t->buffer_width + 3u) / 4u;
        uint32_t block[16];
        for (uint32_t y = 0; y < t->h; y += 4u) for (uint32_t x = 0; x < t->w; x += 4u) {
            kz_dxt_block(t->format, s + (y / 4u * across + x / 4u) * size, block);
            for (uint32_t j = 0; j < 4u && y + j < t->h; ++j) for (uint32_t i = 0; i < 4u && x + i < t->w; ++i)
                memcpy(d + (y + j) * dst_pitch + (x + i) * 4u, &block[j * 4u + i], 4u);
        }
        return 0;
    }
    uint32_t pitch = t->buffer_width * bits / 8u;
    if (t->swizzled && pitch < 16u) pitch = 16u;
    const uint32_t row = (t->w * bits + 7u) / 8u;
    uint8_t line[2048 + 16];
    if (row > 2048u) return -3;
    for (uint32_t y = 0; y < t->h; ++y) {
        const uint8_t *from = s + y * pitch;
        if (t->swizzled) { /* blocks of 16 bytes by 8 rows */
            const uint8_t *b = s + (y & ~7u) * pitch + (y & 7u) * 16u;
            for (uint32_t x = 0; x < row; x += 16u, b += 128u) memcpy(line + x, b, 16u);
            from = line;
        }
        uint8_t *to = d + y * dst_pitch;
        switch (t->format) {
        case KZ_T_P4: for (uint32_t x = 0; x < t->w; ++x) to[x] = from[x >> 1] >> (x & 1u) * 4u & 15u; break;
        case KZ_T_P16: for (uint32_t x = 0; x < t->w; ++x) { uint16_t v; memcpy(&v, from + 2u * x, 2u); to[x] = (uint8_t)(v >> t->shift & t->mask); } break;
        case KZ_T_P32: for (uint32_t x = 0; x < t->w; ++x) { uint32_t v; memcpy(&v, from + 4u * x, 4u); to[x] = (uint8_t)(v >> t->shift & t->mask); } break;
        default: memcpy(to, from, row);
        }
    }
    return 0;
}

/* `entries` colors as the texture's values pick them. `reg` is CLUTFORMAT
 * (0xc5): format, shift, mask, start. For P16 and P32 kz_tex_level() has
 * done shift and mask already. */
static inline void kz_tex_palette(uint32_t reg, uint32_t tex_format, const void *clut, uint32_t clut_bytes, uint32_t entries, uint32_t *rgba) {
    const uint32_t format = reg & 3u, start = (reg >> 16 & 31u) << 4, wide = format == 3u ? 4u : 2u;
    const uint32_t shift = tex_format <= KZ_T_P8 ? reg >> 2 & 31u : 0u, mask = tex_format <= KZ_T_P8 ? reg >> 8 & 255u : 255u;
    for (uint32_t i = 0; i < entries; ++i) {
        const uint32_t at = (((i >> shift) & mask) | start) & (format == 3u ? 255u : 511u);
        uint32_t c = 0;
        if ((at + 1u) * wide <= clut_bytes) memcpy(&c, (const uint8_t *)clut + at * wide, wide);
        rgba[i] = format == 0u ? kz_565(c) : format == 1u ? kz_5551(c) : format == 2u ? kz_4444(c) : c;
    }
}

/* A 64 bit hash of contents: two multiply-and-turn lanes over whole words. */
static inline uint64_t kz_hash(const void *p, uint32_t bytes, uint64_t seed) {
    const uint8_t *b = p;
    uint32_t h0 = (uint32_t)seed ^ 0x9e3779b1u, h1 = (uint32_t)(seed >> 32) ^ 0x85ebca6bu ^ bytes, w[2];
    for (; bytes >= 8u; bytes -= 8u, b += 8) {
        memcpy(w, b, 8u);
        h0 = (h0 ^ w[0]) * 0xcc9e2d51u; h0 = (h0 << 15 | h0 >> 17) + h1;
        h1 = (h1 ^ w[1]) * 0x1b873593u; h1 = (h1 << 13 | h1 >> 19) + h0;
    }
    w[0] = w[1] = 0;
    memcpy(w, b, bytes);
    h0 = (h0 ^ w[0]) * 0xcc9e2d51u; h1 = (h1 ^ w[1]) * 0x1b873593u;
    h0 ^= h1 >> 15; h0 *= 0x85ebca6bu; h1 ^= h0 >> 13; h1 *= 0xc2b2ae35u; h0 ^= h1 >> 16;
    return (uint64_t)h1 << 32 | h0;
}
#endif
