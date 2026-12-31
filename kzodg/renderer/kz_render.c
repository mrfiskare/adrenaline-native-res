/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kz_render.h"
#include "kz_cull.h"
#include "kz_shaders.h"
#include "kz_texfast.h"
#include <malloc.h>
#include <psp2/kernel/dmac.h>
#include <psp2/kernel/processmgr.h>
#include <stdlib.h>

enum { FRAGMENTS = 256, VERTICES = 128, TEXTURES = 1024, PALETTES = 1024, LEVELS = 8, HELD_PASSES = 8, OWN_SCENES = 6 /* main.c's target allows 8 in a frame */, MEMO = 512, MEMO_WORDS = 2 + 7 + 3 * LEVELS,
    STAGE = 1536 * 1024 /* the largest texture there is, 512x512 in 32 bits, with its levels */ };

typedef struct { uint32_t key; SceGxmFragmentProgram *fp; uint8_t uniforms; } Fragment;
typedef struct { uint32_t vtype, step, variant; SceGxmVertexProgram *vp; } Vertex;
/* A converted texture: found by where its bytes are and how they are read,
 * right as long as they hash to the same. */
typedef struct { uint64_t hash; uint8_t *data; uint32_t bytes, drawn; uint8_t turned, blocks; } Version; /* `drawn`: the last scene that read it; `turned`: in the GPU's order; `blocks`: still DXT */
enum { VERSIONS = 4, IN_FLIGHT = 4 /* scenes the GPU can be behind, and one more */ };
typedef struct {
    uint32_t key[4];
    uint32_t looked;      /* the scene that last looked at its bytes */
    uint32_t change;      /* video memory's changes until then */
    uint8_t used, now;    /* `now`: the version its bytes are */
    Version v[VERSIONS];  /* games draw several pictures at one address, and the same ones each frame */
} Texture;
typedef struct { uint64_t hash; uint32_t entries; uint32_t *data; } Palette;
/* What these registers gave earlier in the same picture. */
typedef struct { uint32_t key[MEMO_WORDS]; uint32_t scene, change, transfer; SceGxmTexture made; } Memo;
typedef struct { uint32_t scene, state, kind; KzPixel p; } Looked;
enum { LOOKED = 64 };

static struct {
    SceGxmShaderPatcher *patcher;
    SceGxmShaderPatcherId vid[96], fid[KZ_PROGRAMS];
    Fragment fragments[FRAGMENTS];
    Vertex vertices[VERTICES];
    unsigned nvertices; uint8_t last_vertex[64]; /* by what was asked for */
    int slot[KZ_PROGRAMS][KZ_UNIFORMS];
    Texture textures[TEXTURES];
    Palette palettes[PALETTES];
    Memo memo[MEMO];
    Looked looked[LOOKED];
    uint8_t *stage; /* cached: a texture's bytes on their way */
    uint8_t *texels; uint32_t texel_bytes, texel_used;
    uint32_t *lut_a2b, *lut_b2a4; /* 1 KiB each from R.texels, for alpha_pack */
    const SceGxmVertexProgram *fill_vp; const SceGxmFragmentProgram *fill_fp; /* fill()'s last */
    uint32_t scene, change; /* change: goes up whenever video memory gets other bytes */
} R;

/* ---- memory ---- */

typedef struct { const KzMemory *mem; const KzOut *out; const KzStats *stats; uint32_t write, transfer, waiting, gathered; KzCounts *counts; } Events;

static const uint8_t *guest(const KzMemory *m, uint32_t address, uint32_t *left) {
    address &= 0x3fffffffu;
    if (address >= 0x04000000u && address < 0x04800000u) { const uint32_t o = address & (KZ_VRAM - 1u); *left = KZ_VRAM - o; return m->vram + o; }
    if (address >= KZ_RAM_BASE && address - KZ_RAM_BASE < m->ram_bytes) { *left = m->ram_bytes - (address - KZ_RAM_BASE); return m->ram + (address - KZ_RAM_BASE); }
    *left = 0;
    return NULL;
}
/* Makes the copies up to `upto`, which nothing needed until now. */
static void settle(Events *e, uint32_t upto) {
    for (; e->waiting < upto; ++e->waiting) {
        const KzTransfer *t = &e->out->transfers[e->waiting];
        for (uint32_t y = 0; y < t->rows; ++y) {
            uint32_t a, b;
            const uint8_t *from = guest(e->mem, t->from + y * t->from_pitch, &a);
            uint8_t *to = (uint8_t *)(uintptr_t)guest(e->mem, t->to + y * t->to_pitch, &b);
            if (!from || !to || a < t->row || b < t->row || to < e->mem->vram || to >= e->mem->vram + KZ_VRAM) continue;
            memmove(to, from, t->row);
            e->counts->copied_bytes += t->row;
            ++R.change;
        }
    }
}
static void events_until(Events *e, uint32_t at) {
    while (e->write < e->mem->write_count && e->mem->writes[e->write].at / 4u <= at) {
        const KzWrite *w = &e->mem->writes[e->write++];
        while (e->transfer < e->stats->transfers && e->out->transfers[e->transfer].at < w->at / 4u) ++e->transfer; /* the list's order */
        settle(e, e->transfer);
        for (uint32_t y = 0; y < w->rows; ++y) {
            const uint32_t to = (w->to & (KZ_VRAM - 1u)) + y * w->pitch, from = w->from + y * w->pitch;
            if (to + w->size > KZ_VRAM || from + w->size > e->mem->blob_bytes || !memcmp(e->mem->vram + to, e->mem->blobs + from, w->size)) continue;
            memcpy(e->mem->vram + to, e->mem->blobs + from, w->size);
            ++R.change;
        }
    }
    while (e->transfer < e->stats->transfers && e->out->transfers[e->transfer].at < at) ++e->transfer;
}
/* With a running game nothing is written to video memory: what several copies, or one in
 * rows, have brought by now is put together beside it, on top of what was there. */
static const uint8_t *gather(Events *e, uint32_t a, uint32_t bytes, uint32_t *left) {
    const uint32_t at = (e->gathered + 63u) & ~63u;
    if (bytes > KZ_VRAM - a) bytes = KZ_VRAM - a;
    *left = KZ_VRAM - a;
    if (at + bytes > e->mem->gather_bytes) return e->mem->vram + a;
    uint8_t *const all = e->mem->gather + at;
    e->gathered = at + bytes;
    kz_fetch(all, e->mem->vram + a, bytes);
    for (uint32_t i = 0; i < e->transfer; ++i) {
        const KzTransfer *t = &e->out->transfers[i];
        const uint32_t to = t->to & (KZ_VRAM - 1u);
        if ((t->to & 0x0f800000u) != 0x04000000u || a >= to + t->to_pitch * (t->rows - 1u) + t->row || to >= a + bytes) continue;
        const int whole = t->row == t->to_pitch && t->row == t->from_pitch;
        const uint32_t rows = whole ? 1u : t->rows, row = whole ? t->row * t->rows : t->row;
        for (uint32_t y = 0; y < rows; ++y) {
            const uint32_t begin = to + y * t->to_pitch, low = begin > a ? begin : a, high = begin + row < a + bytes ? begin + row : a + bytes;
            if (low >= high) continue;
            uint32_t there;
            const uint8_t *from = guest(e->mem, t->from + y * t->from_pitch + (low - begin), &there);
            if (from && there >= high - low) kz_fetch(all + (low - a), from, high - low);
        }
    }
    ++R.change; /* the same place may hold something else for the next draw */
    ++e->counts->gathered;
    *left = bytes;
    return all;
}
/* Where the `bytes` at a guest address really come from: what a transfer has
 * just brought from RAM in one piece is read there, and never copied. */
static const uint8_t *source(Events *e, uint32_t address, uint32_t bytes, uint32_t *left, uint32_t *origin) {
    address &= 0x3fffffffu;
    if (address >= 0x04000000u && address < 0x04800000u) {
        const uint32_t a = address & (KZ_VRAM - 1u);
        for (uint32_t i = e->transfer; i > e->waiting; --i) {
            const KzTransfer *t = &e->out->transfers[i - 1u];
            const uint32_t to = t->to & (KZ_VRAM - 1u), size = t->to_pitch * (t->rows - 1u) + t->row;
            if (a >= to + size || to >= a + bytes) continue;
            const int whole = t->row == t->to_pitch && t->row == t->from_pitch;
            if (whole && a >= to && a + bytes <= to + size && (t->from & 0x3f800000u) != 0x04000000u) {
                *origin = (t->from & 0x3fffffffu) + (a - to);
                return guest(e->mem, *origin, left);
            }
            if (e->mem->live) {
                /* A texture is often larger than what the game fills and draws of it. */
                if (whole && a >= to && (to + size - a) * 2u >= bytes && (t->from & 0x3f800000u) != 0x04000000u) {
                    const uint8_t *from;
                    *origin = (t->from & 0x3fffffffu) + (a - to);
                    from = guest(e->mem, *origin, left);
                    if (*left > to + size - a) *left = to + size - a;
                    return from;
                }
                *origin = address;
                return gather(e, a, bytes, left);
            }
            const uint64_t before = sceKernelGetProcessTimeWide();
            settle(e, e->transfer);
            e->counts->us_replay += (uint32_t)(sceKernelGetProcessTimeWide() - before);
            break;
        }
    }
    *origin = address;
    return guest(e->mem, address, left);
}

/* ---- textures ---- */

static uint8_t *texels(uint32_t bytes) {
    const uint32_t at = (R.texel_used + 63u) & ~63u;
    if (at + bytes > R.texel_bytes) return NULL;
    R.texel_used = at + bytes;
    return R.texels + at;
}
/* The hash of `bytes`, all or the first 64 of each KiB. `keep`: they all go there too. */
static uint64_t look(const uint8_t *p, uint32_t bytes, int check, uint64_t seed, uint8_t *keep, KzCounts *c) {
    uint8_t piece[1024] __attribute__((aligned(8)));
    const uint32_t some = check >= 2 || bytes <= 1024u ? 1024u : 64u;
    for (uint32_t at = 0; at < bytes; at += 1024u) {
        const uint32_t left = bytes - at < 1024u ? bytes - at : 1024u, n = left < some ? left : some;
        uint8_t *to = keep ? keep + at : piece;
        kz_fetch(to, p + at, keep ? left : n);
        seed = kz_hash(to, n, seed);
        c->hashed_bytes += n;
    }
    return seed;
}

/* The colors of an indexed texture. `sets`: so many levels of a P4 texture, each with 16
 * colors of its own (the texture mode's bit 8): the PSP goes on 16 further for each. */
static int palette(Events *e, const uint32_t *r, uint32_t format, uint32_t sets, uint32_t **to) {
    KzCounts *c = e->counts;
    const uint32_t entries = format == 4u ? 16u * sets : 256u, clut_wide = (r[0xc5] & 3u) == 3u ? 4u : 2u;
    const uint32_t loaded = (r[0xc4] & 63u) * 32u, address = (r[KZ_CLUT_LOW] & 0xfffff0u) | (r[KZ_CLUT_HIGH] & 0x0f0000u) << 8;
    uint32_t left, org, bytes = loaded ? loaded : 256u * clut_wide;
    const uint8_t *clut = source(e, address, bytes, &left, &org);
    if (!clut) left = 0; /* never loaded, or from nowhere: zeros */
    if (bytes > left) bytes = left;
    uint32_t local[256 + 1];
    /* Read once: the PSP's memory is slow for the CPU. */
    uint8_t copy[2048] __attribute__((aligned(8)));
    if (bytes > sizeof copy) bytes = sizeof copy;
    if (bytes) kz_fetch(copy, clut, bytes);
    c->hashed_bytes += bytes;
    const uint64_t hash = kz_hash(copy, bytes, (uint64_t)(r[0xc5] & 0x1fffffu) << 8 | format | 1ull << 40);
    uint32_t p = (uint32_t)hash >> 22;
    for (uint32_t i = 0; ; ++i, p = (p + 1u) & (PALETTES - 1u)) {
        if (i == PALETTES) return -7;
        Palette *q = &R.palettes[p];
        if (!q->data) {
            q->data = (uint32_t *)(void *)texels(entries * 4u);
            if (!q->data) return -3;
            if (sets == 1u) kz_tex_palette(r[0xc5], format, copy, bytes, entries, local);
            else for (uint32_t s = 0, skip = 0; s < sets; ++s, skip += 16u * clut_wide)
                kz_tex_palette(r[0xc5], format, copy + (skip < bytes ? skip : 0u), skip < bytes ? bytes - skip : 0u, 16u, local + 16u * s);
            memcpy(q->data, local, entries * 4u);
            q->hash = hash; q->entries = entries;
            ++c->palettes;
        }
        if (q->hash == hash && q->entries == entries) { *to = q->data; return 0; }
    }
}

/* The emulator reads GXM's 4444 textures wrong, so it gets 8888. The Vita reads
 * them right: the original NativeRes hands it the PSP's as they are. */
#ifdef FOR_VITA3K_BUILD
#define WIDE(format) ((format) == 2u)
#else
#define WIDE(format) 0u
#endif

#ifdef KZ_ALL_BLOCKS /* to try it with recordings, where nothing changes */
#define AS_BLOCKS 1
#else
#define AS_BLOCKS !fresh
#endif
/* Whether GXM reads the texture's rows as the PSP wrote them. */
static int as_it_is(const Events *e, const KzTexLevel *l, uint32_t levels, const uint8_t *from) {
    return levels == 1u && l->format <= 3u && !WIDE(l->format) && !l->swizzled && l->w >= 8u && l->buffer_width >= l->w
        && ((from >= e->mem->ram && from < e->mem->ram + e->mem->ram_bytes)); /* what isn't cached: the copying needs no care then */
}
/* From uncached memory to uncached memory: the Vita's copier does a MiB in 3 ms, the CPU in 10 and more. */
static void copy_rows(const KzTexLevel *l, const uint8_t *from, uint32_t bytes, uint32_t wide, uint8_t *to) {
    const uint32_t row = (uint32_t)l->w * wide, step = (uint32_t)l->buffer_width * wide, all = row * l->h;
    uint32_t done = 0;
    if (row == step) {
        done = bytes < all ? bytes : all;
        uint32_t at = 0;
        if (done >= 16384u) while (at < done) {
            const uint32_t n = done - at < 262144u ? done - at : 262144u;
            if (sceDmacMemcpy(to + at, from + at, n) < 0) break;
            at += n;
        }
        if (at < done) kz_fetch(to + at, from + at, done - at);
    } else for (uint32_t at = 0; done < all; done += row, at += step) {
        const uint32_t there = at >= bytes ? 0u : bytes - at < row ? bytes - at : row;
        if (there) kz_fetch(to + done, from + at, there);
        if (there < row) { done += there; break; }
    }
    if (done < all) memset(to + done, 0, all - done);
}

static int texture_made(Events *e, const uint32_t *r, int check, SceGxmTexture *to) {
    static const SceGxmTextureFormat formats[5] = {
        SCE_GXM_TEXTURE_FORMAT_U5U6U5_BGR, SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ABGR, SCE_GXM_TEXTURE_FORMAT_U4U4U4U4_ABGR,
        SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, SCE_GXM_TEXTURE_FORMAT_P8_ABGR,
    };
    static const SceGxmTextureFormat packed[3] = { SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR, SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR, SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR };
    KzCounts *c = e->counts;
    const int drawn = check & 4; /* by the PSP, for this picture: always new */
    check &= 3;
    ++c->looked_up;
    e->gathered = 0;
    const uint32_t gathered = c->gathered;
    KzTexLevel level[LEVELS];
    const uint8_t *from[LEVELS];
    uint32_t have[LEVELS], origin[LEVELS], n = 1u, filter = r[0xc6];
    const uint32_t format = (r[0xc3] & 15u) <= 10u ? r[0xc3] & 15u : 0u;
    if ((filter & 4u) && !((r[0xc8] & 3u) == 1u && (int8_t)(r[0xc8] >> 16) <= 0)) n += r[0xc2] >> 16 & 7u;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t lw = kz_texture_log(r[0xb8 + i]), lh = kz_texture_log(r[0xb8 + i] >> 8);
        KzTexLevel *t = &level[i];
        *t = (KzTexLevel){ (uint16_t)(1u << lw), (uint16_t)(1u << lh), (uint16_t)(r[0xa8 + i] & 0x7ffu), (uint8_t)format, r[0xc2] & 1u, r[0xc5] >> 2 & 31u, r[0xc5] >> 8 & 255u };
        if (!t->buffer_width) t->buffer_width = t->w;
        /* GXM's levels halve; what doesn't ends the chain. */
        if (i && (t->w != (level[i - 1].w > 1u ? level[i - 1].w / 2u : 1u) || t->h != (level[i - 1].h > 1u ? level[i - 1].h / 2u : 1u))) { n = i; break; }
        from[i] = source(e, (r[0xa0 + i] & 0xfffff0u) | (r[0xa8 + i] & 0x0f0000u) << 8, kz_tex_source_bytes(t), &have[i], &origin[i]);
        if (!from[i]) { if (!i) return -1; n = i; break; }
    }
    if (c->gathered != gathered) {
        c->tex[0] = (r[0xa0] & 0xfffff0u) | (r[0xa8] & 0x0f0000u) << 8; c->tex[1] = r[0xb8] & 0xffffu;
        c->tex[2] = format << 16 | (r[0xa8] & 0x7ffu); c->tex[3] = kz_tex_source_bytes(&level[0]);
    }
    const uint32_t indexed = format >= 4u && format <= 7u, wide = kz_tex_out_bytes(format) << WIDE(format);
    const uint32_t sets = format == 4u && (r[0xc2] >> 8 & 1u) ? n : 1u;
    const uint32_t key[4] = { origin[0], r[0xb8] | format << 16 | (r[0xc2] & 1u) << 20 | n << 21 | (format == 6u || format == 7u ? 1u << 24 : 0u),
        (uint32_t)level[0].buffer_width | (sets > 1u ? 1u << 11 : 0u) | (format == 6u || format == 7u ? (r[0xc5] & 0xfffcu) << 12 : 0u), n > 1u ? origin[1] : 0u };
    uint32_t at = ((key[0] ^ key[1] * 0x9e3779b1u ^ key[2] * 0x85ebca6bu ^ key[3] * 0xc2b2ae35u) * 0x9e3779b1u) >> 22;
    Texture *t = NULL;
    for (uint32_t i = 0; i < TEXTURES; ++i, at = (at + 1u) & (TEXTURES - 1u)) {
        t = &R.textures[at];
        if (!t->used || !kz_other(t->key, key, sizeof key / 4u)) break;
        t = NULL;
    }
    if (!t) return -2;
    /* Once a scene, and those in video memory also when the list has changed it. */
    const int again = !t->used || (check && t->looked != R.scene) || (origin[0] < KZ_RAM_BASE && t->change != R.change) || (drawn && t->looked != R.scene);
    if (again) {
        uint64_t hash = 0;
        const int fresh = !t->used;
        uint32_t kept = 0, size[LEVELS];
        for (uint32_t i = 0; i < n; ++i) {
            size[i] = kz_tex_source_bytes(&level[i]);
            if (size[i] > have[i]) size[i] = have[i];
            if (kept + size[i] > STAGE) return -8;
            if (!drawn || fresh) hash = look(from[i], size[i], check ? check : 1, hash, fresh ? R.stage + kept : NULL, c);
            kept += (size[i] + 63u) & ~63u;
        }
        if (drawn) hash = 1ull << 63 | R.scene;
        uint32_t v = 0;
        while (v < VERSIONS && !(t->v[v].data && t->v[v].hash == hash)) ++v;
        if (v < VERSIONS) t->now = (uint8_t)v;
        else {
            const uint8_t *stage = R.stage;
            const int plain = !fresh && as_it_is(e, &level[0], n, from[0]); /* a film's picture, say: new for every frame */
            if (!fresh && !plain) for (uint32_t i = 0, at = 0; i < n; at += (size[i] + 63u) & ~63u, ++i) kz_fetch(R.stage + at, from[i], size[i]);
            /* A DXT one that changes, say a film behind a menu, isn't unpacked: 512x512 take 40 ms. */
            const int blocks = AS_BLOCKS && n == 1u && format >= 8u && level[0].w >= 8u && level[0].h >= 8u;
            uint32_t bytes = 0, w = level[0].w, h = level[0].h;
            for (uint32_t i = 0; i < n; ++i) { bytes += ((w + 7u) & ~7u) * h * wide; w = w > 1u ? w / 2u : 1u; h = h > 1u ? h / 2u : 1u; }
            if (blocks) bytes = (uint32_t)level[0].w * level[0].h / (format == 8u ? 2u : 1u);
            /* The oldest goes. Its place is used again, unless the GPU may still read it. */
            v = 0;
            for (uint32_t i = 1; i < VERSIONS && t->v[v].data; ++i) if (!t->v[i].data || R.scene - t->v[i].drawn > R.scene - t->v[v].drawn) v = i;
            uint8_t *data = t->v[v].data && t->v[v].bytes == bytes && R.scene - t->v[v].drawn >= IN_FLIGHT ? t->v[v].data : texels(bytes), *d = data;
            if (!data) return -3;
            t->v[v].data = NULL;
            /* What the game has changed before it may change again: that stays in rows, which are made faster. */
            const int turned = fresh && !KZ_TRYING(KZ_TRY_ROWS) && e->mem->gather && level[0].w >= 8u && level[0].h >= 8u && ((level[0].w + 7u) & ~7u) * level[0].h * wide <= e->mem->gather_bytes;
            if (blocks) kz_tex_blocks(&level[0], stage, size[0], d);
            else if (plain) copy_rows(&level[0], from[0], size[0], wide, d);
            else for (uint32_t i = 0; i < n; ++i) {
                const KzTexLevel *l = &level[i];
                const uint32_t pitch = ((l->w + 7u) & ~7u) * wide, out_bytes = pitch * l->h;
                if (kz_tex_fast(l->w, l->h, l->buffer_width, l->format, l->swizzled, l->shift, l->mask, stage, size[i], turned ? e->mem->gather : d, pitch >> WIDE(format))) return -4;
                uint8_t *const rows = turned ? e->mem->gather : d;
                if (WIDE(format)) for (uint32_t k = out_bytes / 4u; k--; ) ((uint32_t *)(void *)rows)[k] = kz_4444(((const uint16_t *)(void *)rows)[k]);
                if (sets > 1u && i) for (uint32_t k = 0; k < out_bytes; k += 4u) *(uint32_t *)(void *)(rows + k) |= i * 0x10101010u;
                stage += (size[i] + 63u) & ~63u;
                if (turned) { kz_tex_turn(rows, pitch, l->w, l->h, wide, d); d += (uint32_t)l->w * l->h * wide; }
                else d += out_bytes;
            }
            ++c->converted; c->converted_bytes += bytes;
            if (bytes > c->most[3]) { c->most[0] = origin[0]; c->most[1] = r[0xb8] & 0xffffu; c->most[2] = (uint32_t)blocks << 29 | (uint32_t)plain << 28 | (uint32_t)fresh << 24 | n << 20 | format << 16 | (r[0xc2] & 1u) << 15 | (r[0xa8] & 0x7ffu); c->most[3] = bytes; }
            memcpy(t->key, key, sizeof key);
            t->v[v] = (Version){ hash, data, bytes, R.scene, (uint8_t)(turned || blocks), (uint8_t)blocks };
            t->now = (uint8_t)v; t->used = 1;
        }
        t->looked = R.scene; t->change = R.change;
    }
    t->v[t->now].drawn = R.scene;
    if ((t->v[t->now].turned ? sceGxmTextureInitSwizzled : sceGxmTextureInitLinear)(to, t->v[t->now].data, t->v[t->now].blocks ? packed[format - 8u] : formats[WIDE(format) ? 3u : kz_tex_out(format)], level[0].w, level[0].h, n)) return -5;
    if (indexed) {
        uint32_t *data = NULL;
        const int rc = palette(e, r, format, sets, &data);
        if (rc) return rc;
        sceGxmTextureSetPalette(to, data);
    }
    sceGxmTextureSetMinFilter(to, filter & 1u ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(to, filter >> 8 & 1u ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMipFilter(to, n > 1u && (filter & 2u) ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED : SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
    if (n > 1u) {
        int bias = 31 + ((r[0xc8] & 3u) == 0u ? (int8_t)(r[0xc8] >> 16) / 2 : 0); /* eighths of a level, 31 is none */
        sceGxmTextureSetLodBias(to, bias < 0 ? 0u : bias > 63 ? 63u : (unsigned)bias);
    }
    sceGxmTextureSetUAddrMode(to, r[0xc7] & 1u ? SCE_GXM_TEXTURE_ADDR_CLAMP : SCE_GXM_TEXTURE_ADDR_REPEAT);
    sceGxmTextureSetVAddrMode(to, r[0xc7] >> 8 & 1u ? SCE_GXM_TEXTURE_ADDR_CLAMP : SCE_GXM_TEXTURE_ADDR_REPEAT);
    return 0;
}

static int texture(Events *e, const uint32_t *r, int check, SceGxmTexture *to) {
    uint32_t key[MEMO_WORDS], h = 0, own = 0, n = 0; /* its first words say how many there are */
    const uint32_t levels = r[0xc6] & 4u ? (r[0xc2] >> 16 & 7u) + 1u : 1u;
    for (uint32_t i = 0; i < 7u; ++i) key[n++] = r[0xc2 + i];
    if ((r[0xc3] & 15u) >= 4u && (r[0xc3] & 15u) <= 7u) {
        key[n] = r[KZ_CLUT_LOW]; key[n + 1u] = r[KZ_CLUT_HIGH];
        own |= (r[KZ_CLUT_HIGH] >> 16 & 15u) < 8u;
    } else key[n] = key[n + 1u] = 0;
    n += 2u;
    for (uint32_t i = 0; i < levels; ++i) {
        key[n++] = r[0xa0 + i]; key[n++] = r[0xa8 + i]; key[n++] = r[0xb8 + i];
        own |= (r[0xa8 + i] >> 16 & 15u) < 8u; /* in video memory: a transfer may lead elsewhere */
    }
    for (uint32_t i = 0; i < n; ++i) h = (h ^ key[i]) * 0x9e3779b1u ^ h >> 15;
    Memo *m = &R.memo[(h ^ h >> 16) & (MEMO - 1u)];
    if (m->scene == R.scene && (!own || (m->change == R.change && m->transfer == e->transfer)) && !kz_other(m->key, key, n)) {
        *to = m->made;
        ++e->counts->remembered;
        return 0;
    }
    const int rc = texture_made(e, r, check, to);
    if (rc) return rc;
    if (KZ_TRYING(KZ_TRY_SMALL)) return sceGxmTextureInitLinear(to, R.texels, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 0);
    if (KZ_TRYING(KZ_TRY_POINT)) { sceGxmTextureSetMinFilter(to, SCE_GXM_TEXTURE_FILTER_POINT); sceGxmTextureSetMagFilter(to, SCE_GXM_TEXTURE_FILTER_POINT); }
    e->counts->missing |= kz_texture_missing(r);
    memcpy(m->key, key, n * 4u);
    m->scene = R.scene; m->change = R.change; m->transfer = e->transfer; m->made = *to;
    return 0;
}

/* ---- programs ---- */

static SceGxmFragmentProgram *fragment(const KzPixel *p, int *uniforms, int *rc) {
    static const uint8_t ops[6] = { SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FUNC_ADD, SCE_GXM_BLEND_FUNC_SUBTRACT, SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT, SCE_GXM_BLEND_FUNC_MIN, SCE_GXM_BLEND_FUNC_MAX };
    static const uint8_t factors[10] = {
        SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_SRC_COLOR, SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        SCE_GXM_BLEND_FACTOR_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_DST_COLOR, SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
        SCE_GXM_BLEND_FACTOR_DST_ALPHA, SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
    };
    const uint32_t index = kz_program_index(p), mask = (uint32_t)p->write_r | (uint32_t)p->write_g << 1 | (uint32_t)p->write_b << 2;
    const uint32_t key = 1u << 31 | index | (p->op ? (uint32_t)p->op << 9 | (uint32_t)p->src << 12 | (uint32_t)p->dst << 16 : 0u) | mask << 20 | (uint32_t)p->alpha << 23;
    uint32_t at = (key * 0x9e3779b1u) >> 24;
    for (uint32_t i = 0; i < FRAGMENTS; ++i, at = (at + 1u) & (FRAGMENTS - 1u)) {
        Fragment *f = &R.fragments[at];
        if (f->key == key) { *uniforms = f->uniforms; return f->fp; }
        if (f->key) continue;
        const SceGxmProgram *program = (const SceGxmProgram *)kz_fragment_bins[index];
        if (!R.fid[index]) {
            if ((*rc = sceGxmShaderPatcherRegisterProgram(R.patcher, program, &R.fid[index])) != 0) return NULL;
            static const char *const names[KZ_UNIFORMS] = { "test", "env", "fixColor", "fixAlpha", "lod", "key", "keyWide", "look" };
            for (int k = 0; k < KZ_UNIFORMS; ++k) {
                const SceGxmProgramParameter *q = sceGxmProgramFindParameterByName(program, names[k]);
                R.slot[index][k] = q && sceGxmProgramParameterGetCategory(q) == SCE_GXM_PARAMETER_CATEGORY_UNIFORM ? (int)sceGxmProgramParameterGetResourceIndex(q) : -1;
            }
        }
        SceGxmBlendInfo b;
        memset(&b, 0, sizeof b);
        /* All channels when none is held back: a masked draw hides nothing from the GPU. */
        b.colorMask = mask == 7u ? SCE_GXM_COLOR_MASK_ALL
            : (uint8_t)((p->write_r ? SCE_GXM_COLOR_MASK_R : 0) | (p->write_g ? SCE_GXM_COLOR_MASK_G : 0) | (p->write_b ? SCE_GXM_COLOR_MASK_B : 0));
        b.colorFunc = ops[p->op];
        b.colorSrc = p->op ? factors[p->src] : SCE_GXM_BLEND_FACTOR_ONE;
        b.colorDst = p->op ? factors[p->dst] : SCE_GXM_BLEND_FACTOR_ZERO;
        if (p->alpha) {
            b.colorMask &= (uint8_t)~SCE_GXM_COLOR_MASK_A;
            if (p->alpha == 2u) b.colorMask |= SCE_GXM_COLOR_MASK_A;
        }
        b.alphaFunc = p->op ? SCE_GXM_BLEND_FUNC_ADD : SCE_GXM_BLEND_FUNC_NONE;
        b.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE; b.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
        *rc = sceGxmShaderPatcherCreateFragmentProgram(R.patcher, R.fid[index], SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
            mask == 7u && !p->op && p->alpha != 1u ? NULL : &b, (const SceGxmProgram *)kz_vertex_bins[0], &f->fp);
        if (*rc) return NULL;
        f->key = key;
        f->uniforms = 0;
        for (int k = 0; k < KZ_UNIFORMS; ++k) f->uniforms |= R.slot[index][k] >= 0;
        *uniforms = f->uniforms;
        return f->fp;
    }
    *rc = -20;
    return NULL;
}

static const Vertex *vertex(uint32_t vtype, uint32_t step, const KzVertex *kv, int *rc) {
    const uint32_t vt = vtype & 0x81c7ffu, variant = kv->lights * 12u + (kv->bones == 1u ? 0u : kv->bones == 4u ? 4u : 8u) + kv->narrow * 2u + kv->texgen + kv->clip * 48u;
    uint8_t *const last = &R.last_vertex[((vt ^ step << 5 ^ variant << 13) * 0x9e3779b1u) >> 26];
    if (*last < R.nvertices && R.vertices[*last].vtype == vt && R.vertices[*last].step == step && R.vertices[*last].variant == variant) return &R.vertices[*last];
    for (unsigned i = 0; i < R.nvertices; ++i)
        if (R.vertices[i].vtype == vt && R.vertices[i].step == step && R.vertices[i].variant == variant) { *last = (uint8_t)i; return &R.vertices[i]; }
    if (R.nvertices == VERTICES) { *rc = -21; return NULL; }
    const SceGxmProgram *program = (const SceGxmProgram *)kz_vertex_bins[variant];
    if (!R.vid[variant] && (*rc = sceGxmShaderPatcherRegisterProgram(R.patcher, program, &R.vid[variant])) != 0) return NULL;
    static const uint8_t whole[5] = { SCE_GXM_ATTRIBUTE_FORMAT_U8, SCE_GXM_ATTRIBUTE_FORMAT_U8, SCE_GXM_ATTRIBUTE_FORMAT_U16, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32 };
    static const uint8_t sign[5] = { SCE_GXM_ATTRIBUTE_FORMAT_S8, SCE_GXM_ATTRIBUTE_FORMAT_S8, SCE_GXM_ATTRIBUTE_FORMAT_S16, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32 };
    KzFormat f;
    kz_format(vtype, &f);
    if (f.position == 0xffffu) { *rc = -22; return NULL; }
    const uint32_t bones = f.weight == 0xffffu ? 0u : (vtype >> 14 & 7u) + 1u;
    const struct { const char *name; uint32_t at, format, n; } all[] = {
        { "aPosition", f.position, sign[f.unit[3]], 3u },
        { "aTexcoord", f.texcoord == 0xffffu ? 0u : f.texcoord, whole[f.unit[1]], 2u },
        { "aColor", f.color == 0xffffu ? 0u : f.color, kv->narrow ? SCE_GXM_ATTRIBUTE_FORMAT_U8 : SCE_GXM_ATTRIBUTE_FORMAT_U8N, kv->narrow ? 2u : 4u },
        { "aNormal", f.normal == 0xffffu ? 0u : f.normal, sign[f.unit[2]], 3u },
        { "aWeight", 0u, whole[f.unit[0]], 1u },
        { "aWeights0", 0u, whole[f.unit[0]], bones > 4u ? 4u : bones ? bones : 1u },
        { "aWeights1", bones > 4u ? 4u * f.unit[0] : 0u, whole[f.unit[0]], bones > 4u ? bones - 4u : 1u },
    };
    SceGxmVertexAttribute attributes[7];
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; ++i) {
        const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(program, all[i].name);
        if (!p || sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE) continue;
        attributes[n++] = (SceGxmVertexAttribute){ .offset = (uint16_t)all[i].at, .format = (uint8_t)all[i].format,
            .componentCount = (uint8_t)all[i].n, .regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p) };
    }
    const SceGxmVertexStream stream = { .stride = (uint16_t)step, .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
    Vertex *v = &R.vertices[R.nvertices];
    if ((*rc = sceGxmShaderPatcherCreateVertexProgram(R.patcher, R.vid[variant], attributes, n, &stream, 1, &v->vp)) != 0) return NULL;
    v->vtype = vt; v->step = step; v->variant = variant;
    ++R.nvertices;
    return v;
}

int kz_render_open(SceGxmShaderPatcher *patcher, uint8_t *memory, uint32_t bytes) {
    memset(&R, 0, sizeof R);
    R.patcher = patcher; R.texels = memory; R.texel_bytes = bytes;
    R.stage = memalign(64, STAGE);
    return R.stage ? 0 : -9;
}
void kz_render_forget(void) {
    memset(R.textures, 0, sizeof R.textures); memset(R.palettes, 0, sizeof R.palettes); memset(R.memo, 0, sizeof R.memo);
    R.texel_used = 0; R.lut_a2b = R.lut_b2a4 = NULL;
}
uint32_t kz_render_texel_bytes(void) { return R.texel_used; }
void kz_render_close(void) {
    for (unsigned i = 0; i < R.nvertices; ++i) sceGxmShaderPatcherReleaseVertexProgram(R.patcher, R.vertices[i].vp);
    for (unsigned i = 0; i < FRAGMENTS; ++i) if (R.fragments[i].key) sceGxmShaderPatcherReleaseFragmentProgram(R.patcher, R.fragments[i].fp);
    for (unsigned i = 0; i < KZ_PROGRAMS; ++i) if (R.fid[i]) sceGxmShaderPatcherUnregisterProgram(R.patcher, R.fid[i]);
    for (unsigned i = 0; i < 96u; ++i) if (R.vid[i]) sceGxmShaderPatcherUnregisterProgram(R.patcher, R.vid[i]);
    free(R.stage);
    memset(&R, 0, sizeof R);
}

/* ---- the scene ---- */

static uint32_t vertex_color(const uint8_t *v, uint32_t vtype) {
    KzFormat f;
    kz_format(vtype, &f);
    uint32_t c = 0;
    memcpy(&c, v + f.color, (vtype >> 2 & 7u) == 7u ? 4u : 2u);
    switch (vtype >> 2 & 7u) {
    case 7: return c;
    case 6: return (c & 15u) * 17u | (c >> 4 & 15u) * 17u << 8 | (c >> 8 & 15u) * 17u << 16 | (c >> 12) * 17u << 24;
    case 5: return (c & 31u) * 255u / 31u | (c >> 5 & 31u) * 255u / 31u << 8 | (c >> 10 & 31u) * 255u / 31u << 16 | (c >> 15) * 255u << 24;
    default: return (c & 31u) * 255u / 31u | (c >> 5 & 63u) * 255u / 63u << 8 | (c >> 11) * 255u / 31u << 16 | 255u << 24;
    }
}
static uint32_t vertex_alpha(const uint8_t *v, uint32_t vtype, uint32_t material) {
    KzFormat f;
    kz_format(vtype, &f);
    return f.color == 0xffffu ? material & 255u : vertex_color(v, vtype) >> 24;
}

/* A finished picture of ours as a texture. Its alpha counts as 1, for the PSP's is in our stencil, unless store_alpha() put it there. */
static int picture_texture(const uint32_t *pixels, uint32_t filter, int alpha, SceGxmTexture *t) {
    const int rc = sceGxmTextureInitLinear(t, pixels, alpha ? SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR : SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1BGR, KZ_PITCH, KZ_H, 0);
    if (rc) return rc;
    sceGxmTextureSetMinFilter(t, filter & 1u ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(t, filter >> 8 & 1u ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    return 0;
}
/* Its depth, 0..1 in red. */
static int depth_texture(const SceGxmDepthStencilSurface *depth, SceGxmTexture *t) {
    const int rc = sceGxmTextureInitTiled(t, depth->depthData, SCE_GXM_TEXTURE_FORMAT_U24X8_DS, KZ_PITCH, KZ_H, 0);
    if (rc) return rc;
    sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    return 0;
}
/* The coordinates count in the PSP's texture; ours is the 480x272 of it that show. */
static void picture_coordinates(const uint32_t *r, KzVertex *v) {
    const uint32_t deep = kz_own_depth(r), shift = (r[0xd2] & 3u) == 3u && !deep ? 2u : 1u, width = r[deep ? 0x9f : 0x9d] & 0x7fcu, off = (((r[0xa0] & 0xfffff0u) - (r[deep ? 0x9e : 0x9c] & 0x1ffff0u)) & 0x1fffffu) >> shift;
    const float w = (float)(1u << kz_texture_log(r[0xb8])) / 480.0f, h = (float)(1u << kz_texture_log(r[0xb8] >> 8)) / 272.0f;
    float *d = v->draw[6];
    if (kz_own_bytes(r)) { d[0] *= 0.5f; d[2] = d[2] * 0.5f - 0.5f / (float)(1u << kz_texture_log(r[0xb8])); } /* two to a pixel, of which it is the second */
    d[0] *= w; d[1] *= h;
    d[2] = d[2] * w + (float)(width ? off % width : 0u) / 480.0f;
    d[3] = d[3] * h + (float)(width ? off / width : 0u) / 272.0f;
}

int kz_canvases_open(KzCanvases *c, uint8_t *color, uint8_t *depth) {
    int rc;
    memset(c, 0, sizeof *c);
    for (uint32_t i = 0; i < KZ_CANVASES; ++i) {
        c->pixels[i] = color + i * KZ_CANVAS_W * KZ_CANVAS_H * 4u;
        if ((rc = sceGxmColorSurfaceInit(&c->surface[i], SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
            SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, KZ_CANVAS_W, KZ_CANVAS_H, KZ_CANVAS_W, c->pixels[i])) != 0) return rc;
    }
    if ((rc = sceGxmDepthStencilSurfaceInit(&c->depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, KZ_CANVAS_W, depth, NULL)) != 0) return rc;
    SceGxmRenderTargetParams rt;
    memset(&rt, 0, sizeof rt);
    rt.width = KZ_CANVAS_W; rt.height = KZ_CANVAS_H; rt.scenesPerFrame = 8; rt.driverMemBlock = -1; rt.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    return sceGxmCreateRenderTarget(&rt, &c->rt);
}
/* A picture beside the main one as a texture, with the PSP's stored alpha where its format has one. `scale`:
 * what the coordinates get, for the part of it that is there. `alpha_chan`: bind as RGBA so .r is A. */
static int canvas_texture(const uint8_t *pixels, uint32_t column, uint32_t row, const uint32_t *r, int alpha_chan, int packed, float scale[3], SceGxmTexture *t) {
    const uint32_t format = r[0xc3] & 15u, h = 1u << kz_texture_log(r[0xb8] >> 8), filter = format < 4u ? r[0xc6] : 0u;
    const uint32_t w = (1u << kz_texture_log(r[0xb8])) >> (format == 5u) /* two bytes to a pixel */;
    const uint32_t wide = w < KZ_CANVAS_W - column ? w : KZ_CANVAS_W - column, high = h < KZ_CANVAS_H - row ? h : KZ_CANVAS_H - row;
    const SceGxmTextureFormat fmt = packed ? (alpha_chan ? SCE_GXM_TEXTURE_FORMAT_U5U5U5U1_RGBA
        : format && format < 4u ? SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ABGR : SCE_GXM_TEXTURE_FORMAT_X1U5U5U5_1BGR)
        : alpha_chan ? SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_RGBA
        : (format && format < 4u ? SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR : SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1BGR);
    const int rc = sceGxmTextureInitLinearStrided(t, pixels + row * KZ_CANVAS_W * 4u + column * (packed ? 2u : 4u), fmt, wide, high, KZ_CANVAS_W * 4u);
    if (rc) return rc;
    scale[2] = format == 5u ? -0.5f / (float)wide : 0.0f; /* of which it is the second */
    scale[0] = (float)w / (float)wide; scale[1] = (float)h / (float)high;
    sceGxmTextureSetMinFilter(t, filter & 1u ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(t, filter >> 8 & 1u ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    return 0;
}
static int alpha_pack_luts(void) {
    if (R.lut_a2b && R.lut_b2a4) return 0;
    uint32_t *a2b = (uint32_t *)(void *)texels(256u * 4u);
    uint32_t *b2a = (uint32_t *)(void *)texels(256u * 4u);
    if (!a2b || !b2a) return -3;
    for (uint32_t i = 0; i < 256u; ++i) {
        a2b[i] = i << 16;
        b2a[i] = ((i >> 4) * 17u) << 24;
    }
    R.lut_a2b = a2b; R.lut_b2a4 = b2a;
    return 0;
}

/* The whole picture in one color, or from another picture. As a draw: GXM has no clear of its own. */
/* `stencil`: -1, or only the alpha, and only where the stencil has that. `side`: clip to a side pass, or NULL for the main picture. */
enum { CUT = -2 }; /* for fill()'s `stencil` */
static int fill(const KzTarget *to, uint32_t color, uint32_t alpha, int stencil, const uint32_t *pixels, const KzPass *side, uint32_t *used) {
    static const float at[6][5] = { { 0, 0, 0, 0, 0 }, { 480, 0, 480, 0, 0 }, { 0, 272, 0, 272, 0 }, { 0, 272, 0, 272, 0 }, { 480, 0, 480, 0, 0 }, { 480, 272, 480, 272, 0 } };
    static uint32_t r[256], m[128];
    static KzPixel p;
    static KzVertex v;
    float bones[24][4];
    int uniforms, rc = 0;
    memset(r, 0, sizeof r);
    r[0x12] = 0x800183u; r[0xd5] = 479u | 271u << 10; r[0x55] = color & 0xffffffu; r[0x58] = alpha; r[0x50] = 1u;
    if (pixels) { r[0x1e] = 1u; r[0xc9] = 3u; r[0xb8] = 0x909u; r[0x9d] = 512u; }
    kz_pixel(r, KZ_TRIANGLES, &p);
    if (stencil >= 0) { p.write_r = p.write_g = p.write_b = 0; p.alpha = 2u; }
    if (stencil == CUT) { p.op = 3u; p.src = KZ_F_INV_DST_COLOR; p.dst = KZ_F_ONE; p.alpha = 1u; } /* there - color * (1 - there) */
    v.half[0] = 240.0f; v.half[1] = 136.0f;
    kz_vertex(r, m, &p, &v);
    if (pixels) {
        SceGxmTexture t;
        if ((rc = picture_texture(pixels, 0, 0, &t)) != 0) return rc;
        sceGxmSetFragmentTexture(to->ctx, 0, &t);
        picture_coordinates(r, &v);
    }
    kz_bones(m, 0, v.bones, bones);
    const SceGxmFragmentProgram *fp = fragment(&p, &uniforms, &rc);
    if (!fp) return rc;
    const Vertex *vp = vertex(r[0x12], 20u, &v, &rc);
    if (!vp) return rc;
    uint8_t *u = to->uniforms + *used;
    if (*used + v.draw_vectors * 16u + v.bones * 48u + sizeof at + 32u > to->uniform_bytes) return -24;
    R.fill_vp = vp->vp; R.fill_fp = fp;
    sceGxmSetFragmentProgram(to->ctx, fp);
    if (uniforms) {
        void *to_gpu = NULL;
        if ((rc = sceGxmReserveFragmentDefaultUniformBuffer(to->ctx, &to_gpu)) != 0) return rc;
        const int *slot = R.slot[kz_program_index(&p)];
        for (int k = 0; k < KZ_UNIFORMS; ++k) if (slot[k] >= 0) memcpy((float *)to_gpu + slot[k], p.uniform[k], 16);
    }
    sceGxmSetVertexProgram(to->ctx, vp->vp);
    sceGxmSetFrontDepthFunc(to->ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(to->ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontStencilFunc(to->ctx, stencil >= 0 ? SCE_GXM_STENCIL_FUNC_EQUAL : SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, stencil >= 0 ? 0xffu : 0, 0);
    if (stencil >= 0) sceGxmSetFrontStencilRef(to->ctx, (uint32_t)stencil);
    sceGxmSetCullMode(to->ctx, SCE_GXM_CULL_NONE);
    if (side) {
        const uint32_t left = side->keeps ? (side->x < KZ_CANVAS_W ? side->x : KZ_CANVAS_W - 1u) : 0u;
        const uint32_t right = side->keeps ? ((uint32_t)side->x + side->w < KZ_CANVAS_W ? (uint32_t)side->x + side->w : KZ_CANVAS_W) : KZ_CANVAS_W;
        const uint32_t bottom = side->keeps ? (side->h < KZ_CANVAS_H ? side->h : KZ_CANVAS_H) : KZ_CANVAS_H;
        sceGxmSetRegionClip(to->ctx, SCE_GXM_REGION_CLIP_OUTSIDE, left, 0, (right > left ? right : left + 1u) - 1u, (bottom ? bottom : 1u) - 1u);
    } else sceGxmSetRegionClip(to->ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, KZ_W - 1u, KZ_H - 1u);
    memcpy(u, v.draw, v.draw_vectors * 16u); sceGxmSetVertexUniformBuffer(to->ctx, 0, u); u += v.draw_vectors * 16u;
    memcpy(u, bones, v.bones * 48u); sceGxmSetVertexUniformBuffer(to->ctx, 1, u); u += v.bones * 48u;
    memcpy(u, at, sizeof at); sceGxmSetVertexStream(to->ctx, 0, u); u += sizeof at;
    uint16_t *index = (uint16_t *)(void *)u;
    for (uint16_t i = 0; i < 6u; ++i) index[i] = i;
    u += 24u; /* `at` ends 8 bytes past a 16 */
    *used = (uint32_t)(u - to->uniforms);
    return sceGxmDraw(to->ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, index, 6);
}
/* What a list that doesn't clear the screen draws over. A scene loads what its surface holds by itself. */
static int start(const KzTarget *to, const uint32_t *there, uint32_t *used) {
    return to->before == there && there ? 0 : fill(to, to->fill_color, 255u, -1, to->before, NULL, used);
}
/* Copies a rectangle 1:1 from another canvas (preserving RGBA) into the currently bound canvas. */
static int canvas_copy(const KzTarget *to, const uint8_t *src_pixels, uint32_t src_x, const KzPass *dst, int packed, uint32_t *used) {
    static const float at[6][5] = { { 0, 0, 0, 0, 0 }, { 512, 0, 512, 0, 0 }, { 0, 272, 0, 272, 0 }, { 0, 272, 0, 272, 0 }, { 512, 0, 512, 0, 0 }, { 512, 272, 512, 272, 0 } };
    static uint32_t r[256], m[128];
    static KzPixel p;
    static KzVertex v;
    float bones[24][4];
    int uniforms, rc = 0;
    memset(r, 0, sizeof r);
    r[0x12] = 0x800183u; r[0xd5] = (KZ_CANVAS_W - 1u) | (KZ_CANVAS_H - 1u) << 10; r[0x55] = 0xffffffu; r[0x58] = 255u; r[0x50] = 1u;
    r[0x1e] = 1u; r[0xc9] = 0x103u; r[0xb8] = 0x909u; r[0x9d] = KZ_CANVAS_W;
    kz_pixel(r, KZ_TRIANGLES, &p);
    p.own = 0u; p.func = 4u; p.tcc = 1u; p.fog = 0u; p.test = 0u; p.key = 0u; p.lod = 0u; p.fix = 0u; p.op = 0u;
    p.write_r = p.write_g = p.write_b = 1; p.alpha = 2u;
    p.uniform[1][3] = 1.0f;
    v.half[0] = KZ_CANVAS_W / 2.0f; v.half[1] = KZ_CANVAS_H / 2.0f;
    kz_vertex(r, m, &p, &v);
    v.draw[6][0] = 1.0f / (float)KZ_CANVAS_W; v.draw[6][1] = 1.0f / (float)KZ_CANVAS_H;
    v.draw[6][2] = ((float)src_x - (float)dst->x) / (float)KZ_CANVAS_W; v.draw[6][3] = 0.0f;
    SceGxmTexture t;
    rc = packed ? sceGxmTextureInitLinearStrided(&t, src_pixels, SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ABGR, KZ_CANVAS_W, KZ_CANVAS_H, KZ_CANVAS_W * 4u)
        : sceGxmTextureInitLinear(&t, src_pixels, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, KZ_CANVAS_W, KZ_CANVAS_H, 0);
    if (rc) return rc;
    sceGxmTextureSetMinFilter(&t, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(&t, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetUAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmSetFragmentTexture(to->ctx, 0, &t);
    kz_bones(m, 0, v.bones, bones);
    const SceGxmFragmentProgram *fp = fragment(&p, &uniforms, &rc);
    if (!fp) return rc;
    const Vertex *vp = vertex(r[0x12], 20u, &v, &rc);
    if (!vp) return rc;
    uint8_t *u = to->uniforms + *used;
    if (*used + v.draw_vectors * 16u + v.bones * 48u + sizeof at + 32u > to->uniform_bytes) return -24;
    sceGxmSetFragmentProgram(to->ctx, fp);
    if (uniforms) {
        void *to_gpu = NULL;
        if ((rc = sceGxmReserveFragmentDefaultUniformBuffer(to->ctx, &to_gpu)) != 0) return rc;
        const int *slot = R.slot[kz_program_index(&p)];
        for (int k = 0; k < KZ_UNIFORMS; ++k) if (slot[k] >= 0) memcpy((float *)to_gpu + slot[k], p.uniform[k], 16);
    }
    sceGxmSetVertexProgram(to->ctx, vp->vp);
    sceGxmSetFrontDepthFunc(to->ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(to->ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontStencilFunc(to->ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0, 0);
    sceGxmSetCullMode(to->ctx, SCE_GXM_CULL_NONE);
    const uint32_t left = dst->x < KZ_CANVAS_W ? dst->x : KZ_CANVAS_W - 1u;
    const uint32_t right = (uint32_t)dst->x + dst->w < KZ_CANVAS_W ? (uint32_t)dst->x + dst->w : KZ_CANVAS_W;
    const uint32_t bottom = dst->h < KZ_CANVAS_H ? dst->h : KZ_CANVAS_H;
    sceGxmSetRegionClip(to->ctx, SCE_GXM_REGION_CLIP_OUTSIDE, left, 0, (right > left ? right : left + 1u) - 1u, (bottom ? bottom : 1u) - 1u);
    memcpy(u, v.draw, v.draw_vectors * 16u); sceGxmSetVertexUniformBuffer(to->ctx, 0, u); u += v.draw_vectors * 16u;
    memcpy(u, bones, v.bones * 48u); sceGxmSetVertexUniformBuffer(to->ctx, 1, u); u += v.bones * 48u;
    memcpy(u, at, sizeof at); sceGxmSetVertexStream(to->ctx, 0, u); u += sizeof at;
    uint16_t *index = (uint16_t *)(void *)u;
    for (uint16_t i = 0; i < 6u; ++i) index[i] = i;
    u += 24u;
    *used = (uint32_t)(u - to->uniforms);
    return sceGxmDraw(to->ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, index, 6);
}
/* Copies 1:1 between 512x272 canvases through the existing LOOK shader:
 * mode 0 seeds scratch .b from dst .a; mode 1 writes scratch .b top 4 bits back into dst .a. */
static int canvas_copy_look(const KzTarget *to, const uint8_t *src_pixels, const KzPass *side, int mode, uint32_t *used) {
    static const float at[6][5] = { { 0, 0, 0, 0, 0 }, { 512, 0, 512, 0, 0 }, { 0, 272, 0, 272, 0 }, { 0, 272, 0, 272, 0 }, { 512, 0, 512, 0, 0 }, { 512, 272, 512, 272, 0 } };
    static uint32_t r[256], m[128];
    static KzPixel p;
    static KzVertex v;
    float bones[24][4];
    int uniforms, rc = 0;
    memset(r, 0, sizeof r);
    r[0x12] = 0x800183u; r[0xd5] = (KZ_CANVAS_W - 1u) | (KZ_CANVAS_H - 1u) << 10; r[0x55] = 0xffffffu; r[0x58] = 255u; r[0x50] = 1u;
    r[0x1e] = 1u; r[0xc9] = 0x103u; r[0xb8] = 0x909u; r[0x9d] = KZ_CANVAS_W;
    kz_pixel(r, KZ_TRIANGLES, &p);
    p.own = 2u; p.func = 4u; p.tcc = 1u; p.fog = 0u; p.test = 0u; p.key = 0u; p.lod = 0u; p.fix = 0u; p.op = 0u;
    p.uniform[1][3] = 1.0f;
    p.uniform[7][0] = mode ? 0.0f : 255.0f / 256.0f;
    p.uniform[7][1] = 0.0f;
    p.uniform[7][2] = mode ? 255.0f / 256.0f : 0.0f;
    p.uniform[7][3] = 0.5f / 256.0f;
    if (mode) { p.write_r = p.write_g = p.write_b = 0; p.alpha = 2u; }
    else { p.write_r = p.write_g = p.write_b = 1; p.alpha = 2u; }
    v.half[0] = KZ_CANVAS_W / 2.0f; v.half[1] = KZ_CANVAS_H / 2.0f;
    kz_vertex(r, m, &p, &v);
    v.draw[6][0] = 1.0f / (float)KZ_CANVAS_W; v.draw[6][1] = 1.0f / (float)KZ_CANVAS_H; v.draw[6][2] = v.draw[6][3] = 0.0f;
    SceGxmTexture t, pal;
    if ((rc = sceGxmTextureInitLinear(&t, src_pixels, mode ? SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR : SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_RGBA, KZ_CANVAS_W, KZ_CANVAS_H, 0)) != 0) return rc;
    sceGxmTextureSetMinFilter(&t, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(&t, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetUAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if ((rc = sceGxmTextureInitLinear(&pal, mode ? R.lut_b2a4 : R.lut_a2b, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 256, 1, 0)) != 0) return rc;
    sceGxmTextureSetMinFilter(&pal, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(&pal, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetUAddrMode(&pal, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(&pal, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmSetFragmentTexture(to->ctx, 0, &t);
    sceGxmSetFragmentTexture(to->ctx, 1, &pal);
    kz_bones(m, 0, v.bones, bones);
    const SceGxmFragmentProgram *fp = fragment(&p, &uniforms, &rc);
    if (!fp) return rc;
    const Vertex *vp = vertex(r[0x12], 20u, &v, &rc);
    if (!vp) return rc;
    uint8_t *u = to->uniforms + *used;
    if (*used + v.draw_vectors * 16u + v.bones * 48u + sizeof at + 32u > to->uniform_bytes) return -24;
    sceGxmSetFragmentProgram(to->ctx, fp);
    if (uniforms) {
        void *to_gpu = NULL;
        if ((rc = sceGxmReserveFragmentDefaultUniformBuffer(to->ctx, &to_gpu)) != 0) return rc;
        const int *slot = R.slot[kz_program_index(&p)];
        for (int k = 0; k < KZ_UNIFORMS; ++k) if (slot[k] >= 0) memcpy((float *)to_gpu + slot[k], p.uniform[k], 16);
    }
    sceGxmSetVertexProgram(to->ctx, vp->vp);
    sceGxmSetFrontDepthFunc(to->ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(to->ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontStencilFunc(to->ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0, 0);
    sceGxmSetCullMode(to->ctx, SCE_GXM_CULL_NONE);
    const uint32_t left = side->x < KZ_CANVAS_W ? side->x : KZ_CANVAS_W - 1u;
    const uint32_t right = (uint32_t)side->x + side->w < KZ_CANVAS_W ? (uint32_t)side->x + side->w : KZ_CANVAS_W;
    const uint32_t bottom = side->h < KZ_CANVAS_H ? side->h : KZ_CANVAS_H;
    sceGxmSetRegionClip(to->ctx, SCE_GXM_REGION_CLIP_OUTSIDE, left, 0, (right > left ? right : left + 1u) - 1u, (bottom ? bottom : 1u) - 1u);
    memcpy(u, v.draw, v.draw_vectors * 16u); sceGxmSetVertexUniformBuffer(to->ctx, 0, u); u += v.draw_vectors * 16u;
    memcpy(u, bones, v.bones * 48u); sceGxmSetVertexUniformBuffer(to->ctx, 1, u); u += v.bones * 48u;
    memcpy(u, at, sizeof at); sceGxmSetVertexStream(to->ctx, 0, u); u += sizeof at;
    uint16_t *index = (uint16_t *)(void *)u;
    for (uint16_t i = 0; i < 6u; ++i) index[i] = i;
    u += 24u;
    *used = (uint32_t)(u - to->uniforms);
    return sceGxmDraw(to->ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, index, 6);
}

/* Which values the PSP's stored alpha can have by now, as steps of its format. */
typedef struct { uint8_t can[256]; uint8_t pass[HELD_PASSES + 1]; uint32_t passes; } Held;

/* Does a group beside the main picture use the alpha the PSP has stored in it? */
static int asks_stored(const uint32_t *r) {
    const uint32_t from = r[0xdf] & 15u, by = r[0xdf] >> 4 & 15u, func = r[0xdb] & 7u;
    if (!(r[0xc3] & 15u) || !(r[0xc9] >> 8 & 1u)) return 0;
    if ((r[0x22] & 1u) && func != 1u && !(func == 7u && !(r[0xdb] >> 8 & r[0xdb] >> 16 & 255u))) return 1;
    return (r[0x21] & 1u) && ((from >= 2u && from <= 9u && from != 4u && from != 5u) || (by >= 2u && by <= 9u && by != 4u && by != 5u));
}
/* Puts the stencil into the picture's alpha, at the end of its scene: value by value, of those it can have. */
static int store_alpha(const KzTarget *to, const Held *h, uint32_t full, const KzPass *side, int skip_zero, uint32_t *used) {
    int rc = 0;
    for (uint32_t v = skip_zero ? 1u : 0u, n = 0; v <= full && n < 16u && !rc; ++v) if (h->can[v]) { rc = fill(to, 0, v * 255u / full, (int)v, NULL, side, used); ++n; }
    return rc;
}

/* The values a group that asks for them meets: one pass each. It stores later, in a pass without color. */
static int held_values(Held *h, const KzPixel *p) {
    int more = 0;
    h->passes = 0;
    for (uint32_t v = 0; v <= p->s_full; ++v) {
        if (!h->can[v] || (p->stencil && !kz_compare(p->s_func, p->s_ref & p->s_mask, v & p->s_mask))) continue;
        if (h->passes < HELD_PASSES) h->pass[h->passes++] = (uint8_t)v;
        else more = 1;
    }
    return more;
}
static void held_after(Held *h, const KzPixel *p, uint32_t cleared) {
    if (p->clear_stencil) { h->can[cleared & p->s_full] = 1; return; }
    if (!p->stencil || !p->s_write || !(p->s_fail | p->s_zfail | p->s_pass)) return;
    uint8_t now[256];
    memcpy(now, h->can, sizeof now);
    for (uint32_t v = 0; v <= p->s_full; ++v) {
        if (!now[v]) continue;
        if (kz_compare(p->s_func, p->s_ref & p->s_mask, v & p->s_mask)) { h->can[kz_stencil_after(p, p->s_pass, v)] = 1; h->can[kz_stencil_after(p, p->s_zfail, v)] = 1; }
        else h->can[kz_stencil_after(p, p->s_fail, v)] = 1;
    }
}

/* Does this draw have to see what others have drawn since the last scene began?
 * `dirty`: the colors they wrote, 1 red, 2 green, 4 blue, 8 the depth; `made`: scenes begun. */
static int new_scene(const uint32_t *r, uint32_t own, uint32_t *dirty, uint32_t made) {
    const uint32_t mask = (r[0xd3] & 1u) ? (r[0xd3] & 0x100u ? 0u : 0xffffffu) : r[0xe8] & 0xffffffu;
    const uint32_t writes = ((mask & 255u) != 255u ? 1u : 0u) | ((mask >> 8 & 255u) != 255u ? 2u : 0u) | (mask >> 16 != 255u ? 4u : 0u);
    uint32_t reads = own ? writes : 0u;
    if (own == 2u) {
        float look[4];
        kz_own_picture(r, look);
        reads = look[0] > 0.0f ? 1u : look[1] > 0.0f ? 2u : 4u;
    }
    if (own == 3u) reads = 8u;
    const int begins = (*dirty & reads) != 0u && made < OWN_SCENES;
    if (begins) *dirty = 0u;
    *dirty |= writes | ((r[0xd3] & 1u) ? r[0xd3] >> 7 & 8u : (r[0x23] & 1u) && !(r[0xe7] & 1u) ? 8u : 0u);
    return begins;
}

/* Some games draw larger than the screen and shrink the result into place with
 * one last copy out of the picture itself, in one piece or more. Ours is larger
 * already: the picture is drawn over that whole size instead, and the copy left out.
 * Returns the number of groups that make up such a copy from group `at` on. */
static uint32_t shrinking_copy(const KzOut *out, const KzStats *stats, uint32_t at, float *half) {
    float most[4] = { 0.0f, 0.0f, 0.0f, 0.0f }; /* x, y on the screen, u, v in the picture */
    uint32_t end = at;
    for (int pass = 0; pass < 2; ++pass) for (uint32_t i = at; pass ? i < end : i < stats->groups; ++i) {
        const KzGroup *g = &out->groups[i];
        const uint32_t *r = out->pool + g->state;
        if (!g->count) { if (!pass) end = i + 1u; continue; }
        const uint32_t psm = r[0xd2] & 3u, stride = r[0x9d] & 0x7fcu, wide = stride * (psm == 3u ? 4u : 2u);
        const uint32_t off = ((r[0xa0] & 0xfffff0u) - (r[0x9c] & 0x1ffff0u)) & 0x1fffffu;
        const int replaces = !(r[0x21] & 1u) || ((r[0xdf] & 0x7ffu) == 0xaau && (r[0xe0] & 0xffffffu) == 0xffffffu && !(r[0xe1] & 0xffffffu));
        const int as_is = (r[0xc9] & 7u) == 3u || (!(r[0xc9] & 7u) && (!(r[0x17] & 1u) || (g->vtype >> 23 & 1u)) && !(g->vtype >> 2 & 7u) && (r[0x55] & 0xffffffu) == 0xffffffu);
        if (g->kind != KZ_SPRITES || !(r[0x1e] & 1u) || (r[0xd3] & 1u) || !wide || (r[0xa8] & 0x7ffu) != stride || (r[0xa8] & 0x0f0000u) != 0x040000u || (r[0xc2] & 1u) || (r[0xc3] & 15u) != psm
            || !replaces || !as_is || (r[0x24] & 1u) || (r[0xc0] & 3u)) break;
        const int through = g->vtype >> 23 & 1u, tt = g->vtype & 3u;
        if (!tt || (g->vtype >> 9 & 3u)) break;
        KzCullView view = { 0 };
        if (!through) kz_cull_view(r, out->pool + g->matrices, NULL, g->vtype, &view);
        KzFormat f;
        kz_format(g->vtype, &f);
        const float from_x = (float)(off % wide) / (psm == 3u ? 4.0f : 2.0f), from_y = (float)(off / wide);
        const float unit = tt == 1u ? 1.0f / 128.0f : tt == 2u ? 1.0f / 32768.0f : 1.0f;
        const float w = through ? 1.0f : unit * (float)(1u << kz_texture_log(r[0xb8])), h = through ? 1.0f : unit * (float)(1u << kz_texture_log(r[0xb8] >> 8));
        int fits = 1;
        for (uint32_t k = 0; k < g->count && fits; ++k) {
            const uint32_t corner = k % 6u;
            if (corner && corner != 5u) continue;
            const uint8_t *v = out->corner + g->base + (uint32_t)out->index[g->first + k] * g->step;
            float now[4];
            for (uint32_t c = 0; c < 2u; ++c) {
                now[c] = kz_number(v + f.position + c * f.unit[3], f.unit[3]);
                const uint8_t *t = v + f.texcoord + c * f.unit[1];
                now[2u + c] = f.unit[1] == 1u ? (float)*t : f.unit[1] == 2u ? (float)(t[0] | t[1] << 8) : kz_number(t, 4u);
            }
            if (!through) {
                const KzCullCorner c = kz_cull_corner(&view, v);
                now[0] = c.x / c.w - (float)(r[0x4c] & 0xffffu) / 16.0f; now[1] = c.y / c.w - (float)(r[0x4d] & 0xffffu) / 16.0f;
                now[2] *= kz_f24(r[0x48]); now[3] *= kz_f24(r[0x49]);
                now[2] += kz_f24(r[0x4a]) / unit; now[3] += kz_f24(r[0x4b]) / unit;
            }
            now[2] = now[2] * w + from_x; now[3] = now[3] * h + from_y;
            if (pass) for (int c = 0; c < 2; ++c) fits &= fabsf(now[2 + c] - now[c] * most[2 + c] / most[c]) < 2.0f;
            else for (int c = 0; c < 4; ++c) { fits &= now[c] > -1.0f; if (now[c] > most[c]) most[c] = now[c]; }
        }
        if (pass && !fits) return 0;
        if (!fits) break;
        if (pass) continue;
        end = i + 1u;
    }
    if (most[0] < 479.0f || most[1] < 271.0f || most[2] < most[0] - 1.0f || most[3] < most[1] - 1.0f || (most[2] < most[0] * 1.02f && most[3] < most[1] * 1.02f)) return 0;
    half[0] = floorf(480.0f * most[2] / most[0] + 0.5f) * 0.5f; half[1] = floorf(272.0f * most[3] / most[1] + 0.5f) * 0.5f;
    return end - at;
}

/* Does the group set the main picture's depth? */
static int beside(const KzOut *out, uint32_t i);
static int cleans_depth(const KzOut *out, uint32_t i) { return out->groups[i].count && !beside(out, i) && (out->pool[out->groups[i].state + 0xd3u] & 0x401u) == 0x401u; }
/* The depth of a corner in through mode, 0..1. */
static float corner_depth(const uint8_t *v, uint32_t vtype) {
    KzFormat f;
    kz_format(vtype, &f);
    const uint8_t *const p = v + f.position + 2u * f.unit[3];
    const float z = f.unit[3] == 4u ? kz_number(p, 4u) : f.unit[3] == 2u ? (float)(p[0] | p[1] << 8) : 0.0f;
    return z <= 0.0f ? 0.0f : z >= 65535.0f ? 1.0f : z / 65535.0f;
}

/* Most of 64 places in the PSP's depth buffer. */
static uint32_t held_depth(const KzMemory *mem, const uint32_t *r) {
    const uint32_t at = r[0x9e] & 0x1ffff0u, pitch = r[0x9f] & 0x7fcu;
    uint16_t seen[64];
    uint32_t best = 0, most = 0;
    if (!mem->vram || !pitch || at + pitch * 2u * 272u > KZ_VRAM) return 0;
    for (uint32_t i = 0; i < 64u; ++i) {
        memcpy(&seen[i], mem->vram + at + ((17u + 34u * (i >> 3)) * pitch + 30u + 60u * (i & 7u)) * 2u, 2);
        uint32_t n = 0;
        for (uint32_t k = 0; k < i; ++k) n += seen[k] == seen[i];
        if (n > most) { most = n; best = i; }
    }
    return seen[best];
}

static int pixel_uniforms(SceGxmContext *ctx, const KzPixel *p, const float (*values)[4]) {
    void *u = NULL;
    const int rc = sceGxmReserveFragmentDefaultUniformBuffer(ctx, &u);
    if (rc) return rc;
    const int *slot = R.slot[kz_program_index(p)];
    for (int k = 0; k < KZ_UNIFORMS; ++k) if (slot[k] >= 0) memcpy((float *)u + slot[k], values[k], 16);
    return 0;
}
volatile uint32_t kz_render_at[2];
#ifdef KZ_LIVE_LIBC
uint32_t kz_try;
uint8_t *kz_try_room; /* 4 KiB the GPU can read */
#endif
/* Is the group of a picture beside the main one? */
static int beside(const KzOut *out, uint32_t i) { return out->groups[i].aux && !out->plan->pass[out->groups[i].aux - 1u].main; }
/* Is it drawn before the main picture? */
static int early(const KzOut *out, uint32_t i) { return out->groups[i].aux && out->plan->pass[out->groups[i].aux - 1u].early; }
/* Does it need the depth that others have left? And that or the stencil? */
static int asks_depth(const uint32_t *r) { return !(r[0xd3] & 1u) && (r[0x23] & 1u) && (r[0xde] & 7u) != 1u; }
static int asks_deep(const KzOut *out, uint32_t i) {
    const uint32_t *r = out->pool + out->groups[i].state;
    return (out->groups[i].asks & KZ_ASKS_ALPHA) || (!(r[0xd3] & 1u) && (r[0x24] & 1u)) || asks_depth(r);
}
/* Ends one that isn't the last. */
static int end_scene(const KzTarget *to, KzCounts *c, uint32_t scene) {
    SceGxmNotification n = { to->scene_note, to->scene_note ? ++*to->scene_value : 0u };
    if (c->scenes < KZ_SCENES) { c->scene_is[c->scenes] = (uint8_t)scene; c->gave[c->scenes] = (uint32_t)sceKernelGetProcessTimeWide(); }
    ++c->scenes;
    return sceGxmEndScene(to->ctx, NULL, to->scene_note ? &n : NULL);
}
int kz_render_scene(const KzTarget *to, const KzMemory *mem, const KzOut *out, const KzStats *stats, KzCounts *c) {
    static const SceGxmDepthFunc depth[8] = {
        SCE_GXM_DEPTH_FUNC_NEVER, SCE_GXM_DEPTH_FUNC_ALWAYS, SCE_GXM_DEPTH_FUNC_EQUAL, SCE_GXM_DEPTH_FUNC_NOT_EQUAL,
        SCE_GXM_DEPTH_FUNC_LESS, SCE_GXM_DEPTH_FUNC_LESS_EQUAL, SCE_GXM_DEPTH_FUNC_GREATER, SCE_GXM_DEPTH_FUNC_GREATER_EQUAL,
    };
    static const SceGxmStencilFunc stencil[8] = {
        SCE_GXM_STENCIL_FUNC_NEVER, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_FUNC_EQUAL, SCE_GXM_STENCIL_FUNC_NOT_EQUAL,
        SCE_GXM_STENCIL_FUNC_LESS, SCE_GXM_STENCIL_FUNC_LESS_EQUAL, SCE_GXM_STENCIL_FUNC_GREATER, SCE_GXM_STENCIL_FUNC_GREATER_EQUAL,
    };
    static const SceGxmStencilOp ops[8] = { SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_ZERO, SCE_GXM_STENCIL_OP_REPLACE, SCE_GXM_STENCIL_OP_INVERT,
        SCE_GXM_STENCIL_OP_INCR, SCE_GXM_STENCIL_OP_DECR, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP };
    SceGxmContext *ctx = to->ctx;
    static KzPixel p; /* the drawing thread's alone */
    static KzVertex v;
    Events e = { mem, out, stats, 0, 0, 0, 0, c };
    memset(c, 0, sizeof *c);
    memset(&p, 0, sizeof p);
    memset(&v, 0, sizeof v);
    ++R.scene;

    /* A picture that is a texture for its own later draws takes a scene more each
     * time: the next one starts from the finished one, on the other surface. */
    uint32_t cuts = 0, shrunk = ~0u, shrunk_end = 0, was_end = 0;
    uint8_t turned = 1;
    for (uint32_t i = 0; i < stats->groups; ++i) {
        if (!out->groups[i].count || out->groups[i].vtype >> 23 & 1u || beside(out, i)) continue;
        turned = kz_f24(out->pool[out->groups[i].state + 0x44u]) < 0.0f;
        break;
    }
    float half[2] = { 240.0f, 136.0f };
    int keep_depth = 0, target = 0;
    uint32_t dirty = 15u, made = 0;
    /* Most pictures never read themselves: then nothing of this is needed. */
    int reads_itself = 0;
    uint32_t reads_alpha = 0;
    for (uint32_t i = 0; i < stats->groups; ++i) {
        const KzGroup *g = &out->groups[i];
        if (!g->count) continue;
        reads_alpha |= g->asks & KZ_ASKS_ALPHA;
        if (beside(out, i)) continue;
        if ((g->asks & KZ_ASKS_VRAM) && !reads_itself) reads_itself = kz_own_picture(out->pool + g->state, NULL) != 0u;
    }
    if (to->other && reads_itself) {
        for (uint32_t i = 0; i < stats->groups; ++i) {
            const uint32_t *r = out->pool + out->groups[i].state;
            if (!out->groups[i].count || beside(out, i)) continue;
            if (shrunk != ~0u && i < shrunk_end) continue;
            if (!cuts && shrunk == ~0u && (r[0x1e] & 1u) && (r[0xa8] & 0x0f0000u) == 0x040000u) {
                const uint32_t n = shrinking_copy(out, stats, i, half);
                if (n) { shrunk = i; shrunk_end = i + n; continue; }
            }
            const uint32_t own = kz_own_picture(r, NULL);
            cuts += (uint32_t)new_scene(r, own, &dirty, cuts);
            if (own == 3u || (cuts && !(r[0xd3] & 1u) && ((r[0x24] & 1u) || ((r[0x23] & 1u) && (r[0xde] & 7u) != 1u)))) keep_depth = 1;
        }
        dirty = 15u;
        target = cuts & 1u;
        c->own_pictures = cuts;
    }
    const SceGxmColorSurface *const surface[2] = { to->color, to->other };
    const uint32_t *const pixels[2] = { to->pixels, to->other_pixels };
    SceGxmDepthStencilSurface deep = *to->depth;
    /* The depth this picture starts from: what most of the PSP's own depth buffer holds. */
    for (uint32_t i = 0; i < stats->groups; ++i) {
        const uint32_t *r = out->pool + out->groups[i].state;
        if (!out->groups[i].count || beside(out, i) || (r[0xd3] & 1u) || !(r[0x23] & 1u) || (r[0xde] & 7u) < 2u) continue;
        float d = mem->live ? 0.0f : (float)held_depth(mem, r) / 65535.0f;
        /* Nothing recorded, and nothing cleaned by this list so far: what the game drew before was on
         * a buffer cleaned as it cleans this one later on (God of War's sky comes before that), or to
         * the far end. */
        int cleans = d > 0.0f;
        for (uint32_t k = 0; k < i && !cleans; ++k) cleans = cleans_depth(out, k);
        if (!cleans) {
            d = (r[0xde] & 7u) == 4u || (r[0xde] & 7u) == 5u ? 1.0f : 0.0f;
            for (uint32_t k = stats->groups; k-- > i; ) if (cleans_depth(out, k)) {
                const KzGroup *const g = &out->groups[k];
                uint32_t left;
                const uint8_t *const at = g->kind != KZ_TRIANGLES ? out->corner + g->base : kz_there(out, mem->ram, mem->ram_bytes, KZ_RAM_BASE, g->base, &left);
                if (at && g->vtype >> 23 & 1u) d = corner_depth(at + (uint32_t)out->index[g->first] * g->step, g->vtype);
                break;
            }
        }
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&deep, 0.5f * d + kz_depth_place(turned));
        break;
    }
    /* One that is left for others and gone on with needs its depth and stencil again. */
    const KzPlan *const plan = to->canvases && out->plan && out->plan->passes ? out->plan : NULL;
    const int packed_5551 = plan && kz_plan_5551(plan);
    uint32_t last_deep = 0; /* the last group that needs the depth or stencil of an earlier scene */
    int whole = 0;          /* one of them needs the depth, not the stencil alone */
    int alpha_there = 0; /* the main picture's stored alpha is in its pixels, for those beside it */
    uint32_t main_psm = 0;
    for (uint32_t k = 0; plan && k < plan->passes; ++k) if (plan->pass[k].main) { main_psm = plan->pass[k].psm; break; }
    if (plan) {
        reads_alpha = 1;
        int scenes = 0, gone = 0; /* the main picture's */
        for (uint32_t i = 0; i < stats->groups; ++i) {
            if (!out->groups[i].count || early(out, i)) continue;
            const uint32_t *r = out->pool + out->groups[i].state;
            if (beside(out, i)) gone = 1;
            else if (!scenes || gone) { ++scenes; gone = 0; }
            if (scenes > 1 && (gone ? asks_stored(r) && kz_plan_main(plan, out->groups[i].aux - 1u, r) : asks_deep(out, i))) { last_deep = i; whole |= !gone && asks_depth(r); }
        }
    }
    /* The stencil alone would be a quarter of the bytes to store and load, but the Vita refuses the
     * scene or its first draw (805b001f; Vita3K doesn't): only tried in the test app. */
    if (last_deep && !whole && !keep_depth && KZ_TRYING(KZ_TRY_STENCIL)) {
        const float ground = sceGxmDepthStencilSurfaceGetBackgroundDepth(&deep);
        deep = to->canvases->stencil;
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&deep, ground);
    }
    if (keep_depth || last_deep) sceGxmDepthStencilSurfaceSetForceStoreMode(&deep, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);

    uint32_t scene = 0;         /* 0: the main picture's, else 1 + the pass */
    int begun = 0, rc = 0;      /* the main picture */
    SceGxmDepthStencilSurface canvas_depth;
    int first = 1, some_early = 0; /* the first of all to be drawn is of the main picture */
    for (uint32_t i = stats->groups; plan && i--; ) if (out->groups[i].count) { first = !beside(out, i); some_early |= early(out, i); }
    if (!first || some_early) scene = ~0u;
    if (!scene) {
        if ((rc = sceGxmBeginScene(ctx, 0, to->rt, NULL, NULL, NULL, surface[target], &deep)) != 0) return rc;
        begun = 1;
    }
    sceGxmSetFrontFragmentProgramEnable(ctx, SCE_GXM_FRAGMENT_PROGRAM_ENABLED);
    sceGxmSetTwoSidedEnable(ctx, SCE_GXM_TWO_SIDED_DISABLED);
    sceGxmSetViewport(ctx, KZ_W / 2.0f, KZ_W / 2.0f, KZ_H / 2.0f, -(KZ_H / 2.0f), 0.5f, 0.5f);

    uint32_t used = 0, todo = 0, held_kind = ~0u, held_vtype = ~0u, held_scissor[2] = { ~0u, ~0u }, held_bone = ~0u, held_bones = 0u;
    const SceGxmVertexProgram *held_vp = NULL;
    const SceGxmFragmentProgram *held_fp = NULL;
    uint32_t held_stencil[2] = { ~0u, ~0u }, held_depth = ~0u, held_cull = ~0u;
    float held_uniform[KZ_UNIFORMS][4], held_range[2] = { 0.5f, 0.5f };
    int uniforms_there = 0, lights_there = 0, was_own = 0;
    const KzPass *was_from = NULL;
    const uint8_t *held_base = NULL;
    int flat = 0; /* no corner of the group lies behind the eye, or only those of some triangles, which are drawn by themselves */
    const uint8_t *vectors = NULL; /* what the vertex program has now */
    float held_draw[20][4]; /* the same, where it is quick to read */
    uint32_t held_vectors = 0;
    int vectors_bound = 0;
    if (begun && to->fill && (rc = start(to, pixels[target], &used)) != 0) goto end;
#define KZ_FAIL(code) do { rc = (code); goto end; } while (0)
    Held held = { .can = { 1 }, .passes = 0 }, other_held, *now_held = &held;
    int side_cleared = 0, from_alpha = 0;
    const float all_half[2] = { KZ_CANVAS_W / 2.0f, KZ_CANVAS_H / 2.0f };
    float place[2] = { KZ_W / 2.0f, KZ_H / 2.0f }, scale[3] = { 1.0f, 1.0f, 0.0f }; /* the viewport, and what a canvas as a texture needs */
    uint32_t pass = 0; /* of a group that is drawn more than once */
    for (uint32_t late = !some_early; late < 2u; ++late, e.transfer = 0)
    for (uint32_t i = 0; i < stats->groups; pass ? (void)0 : (void)++i) {
        if (some_early && out->groups[i].count && early(out, i) == (int)late) { todo = ~0u; v.keep_light = 0; continue; }
        const KzGroup *g = &out->groups[i];
        const uint32_t again = pass;
        kz_render_at[0] = i; kz_render_at[1] = 1;
        if (i + 4u < stats->groups) { /* what another core wrote is far away */
            __builtin_prefetch(g + 5);
            if (g[3].state != g[2].state) for (uint32_t k = 0xa0; k < KZ_POOL_STATE; k += 8u) __builtin_prefetch(out->pool + g[3].state + k);
            if (g[2].state != g[1].state) for (uint32_t k = 0x10; k < 0x60u; k += 8u) __builtin_prefetch(out->pool + g[2].state + k);
            if (g[2].matrices != g[1].matrices) for (uint32_t k = 0; k < 40u; k += 8u) __builtin_prefetch(out->pool + g[2].matrices + k);
        }
        pass = 0;
        if (again) todo |= KZ_PIXEL;
        todo |= g->changed; /* what no draw has taken up yet, also from groups left out */
        if (g->changed & (KZ_LIGHT | KZ_VIEW)) v.keep_light = 0;
#ifdef KZ_STOP /* looking for the group that spoils a picture */
        if (i >= KZ_STOP) break;
#endif
        if (!g->count) continue;
        if (g->kind != held_kind || g->vtype != held_vtype) todo |= KZ_PIXEL | KZ_VERTEX;
        const uint32_t *r = out->pool + g->state;
        if (shrunk != ~0u && i >= shrunk && i < shrunk_end) { half[0] = 240.0f; half[1] = 136.0f; todo = ~0u; held_scissor[0] = ~0u; continue; }
        const int side = beside(out, i);
        if (side && !plan) continue;
        const uint32_t wanted = side ? g->aux : 0u;
        if (side && !scene) {
            alpha_there = 0;
            for (uint32_t k = i; k < stats->groups && !alpha_there && (!out->groups[k].count || beside(out, k)); ++k) {
                if (early(out, k)) continue;
                const uint32_t *q = out->pool + out->groups[k].state;
                alpha_there = out->groups[k].count && (out->groups[k].asks & KZ_ASKS_VRAM) && asks_stored(q) && kz_plan_main(plan, out->groups[k].aux - 1u, q);
            }
            const uint32_t full = main_psm == 3u ? 255u : main_psm == 2u ? 15u : main_psm;
            if (alpha_there && full && (rc = store_alpha(to, &held, full, NULL, 0, &used)) != 0) goto end;
            if (alpha_there && full) for (uint32_t k = 0; k <= full; ++k) c->alphas += held.can[k];
            if (!full) alpha_there = 0;
        }
        const KzPass *const canvas = side ? &plan->pass[g->aux - 1u] : NULL;
        if (wanted != scene) {
            /* Beside each other in one canvas, without depth: one scene. */
            const KzPass *const before = scene && scene != ~0u ? &plan->pass[scene - 1u] : NULL;
            const int joined = side && before && canvas->keeps && before->canvas == canvas->canvas && !before->deep && !canvas->deep && !before->kind && !canvas->kind;
            if (scene != ~0u && !joined) {
                if (before && before->store_alpha && before->psm && before->kind != 1u) {
                    const uint32_t full = before->psm == 3u ? 255u : before->psm == 2u ? 15u : 1u;
                    sceGxmSetViewport(ctx, KZ_CANVAS_W / 2.0f, KZ_CANVAS_W / 2.0f, KZ_CANVAS_H / 2.0f, -(KZ_CANVAS_H / 2.0f), 0.5f, 0.5f);
                    if ((rc = store_alpha(to, &other_held, full, before, !before->kind && before->keeps && !side_cleared, &used)) != 0) goto end;
                    for (uint32_t k = 0; k <= full; ++k) c->alphas += other_held.can[k];
                }
                if ((rc = end_scene(to, c, scene)) != 0) return rc;
#ifdef FOR_VITA3K_BUILD
                sceGxmFinish(ctx);
#endif
                if (before && before->kind == 1u) {
                    const uint32_t vw = ((uint32_t)before->x + before->w + 31u) & ~31u, vh = ((uint32_t)before->h + 31u) & ~31u;
                    const SceGxmValidRegion vr = { (vw < KZ_CANVAS_W ? vw : KZ_CANVAS_W) - 1u, (vh < KZ_CANVAS_H ? vh : KZ_CANVAS_H) - 1u };
                    if (sceGxmBeginScene(ctx, 0, to->canvases->rt, &vr, NULL, NULL, &to->canvases->surface[before->canvas], &canvas_depth) != 0
                        && (rc = sceGxmBeginScene(ctx, 0, to->canvases->rt, NULL, NULL, NULL, &to->canvases->surface[before->canvas], &canvas_depth)) != 0) return rc;
                    sceGxmSetViewport(ctx, KZ_CANVAS_W / 2.0f, KZ_CANVAS_W / 2.0f, KZ_CANVAS_H / 2.0f, -(KZ_CANVAS_H / 2.0f), 0.5f, 0.5f);
                    if ((rc = canvas_copy_look(to, to->canvases->pixels[before->copy_from], before, 1, &used)) != 0) goto end;
                    if ((rc = end_scene(to, c, scene)) != 0) return rc;
#ifdef FOR_VITA3K_BUILD
                    sceGxmFinish(ctx);
#endif
                }
            }
            scene = wanted;
            place[0] = side ? KZ_CANVAS_W / 2.0f : KZ_W / 2.0f; place[1] = side ? KZ_CANVAS_H / 2.0f : KZ_H / 2.0f;
            used = (used + 15u) & ~15u;
            if (joined) ++c->passes;
            else if (side) {
                float d = 0.0f;
                for (uint32_t k = i; k < stats->groups && out->groups[k].aux == g->aux; ++k) {
                    const uint32_t *q = out->pool + out->groups[k].state;
                    if (!out->groups[k].count || (q[0xd3] & 1u) || !(q[0x23] & 1u) || (q[0xde] & 7u) < 2u) continue;
                    d = (q[0xde] & 7u) == 4u || (q[0xde] & 7u) == 5u ? 1.0f : 0.0f;
                    break;
                }
                const uint32_t target_c = canvas->kind == 1u ? canvas->copy_from : canvas->canvas;
                const int packed = packed_5551 && canvas->psm == 1u;
                SceGxmColorSurface packed_surface;
                const SceGxmColorSurface *color = &to->canvases->surface[target_c];
                if (packed) {
                    /* Keep the same byte pitch and allocation as RGBA8. */
                    rc = sceGxmColorSurfaceInit(&packed_surface, SCE_GXM_COLOR_FORMAT_U1U5U5U5_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                        SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, KZ_CANVAS_W, KZ_CANVAS_H, KZ_CANVAS_W * 2u, to->canvases->pixels[target_c]);
                    if (rc) return rc;
                    color = &packed_surface;
                }
                canvas_depth = to->canvases->depth;
                const uint32_t valid_w = (plan->wide[target_c] + 31u) & ~31u, valid_h = (plan->high[target_c] + 31u) & ~31u; /* whole tiles */
                const SceGxmValidRegion valid = { (valid_w < KZ_CANVAS_W ? valid_w : KZ_CANVAS_W) - 1u, (valid_h < KZ_CANVAS_H ? valid_h : KZ_CANVAS_H) - 1u };
                const int store = !!(canvas->deep & KZ_DEEP_STORE);
                const int load = (canvas->deep & KZ_DEEP_LOAD) && before == &plan->pass[canvas->copy_from];
                if (load) sceGxmDepthStencilSurfaceSetForceLoadMode(&canvas_depth, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
                if (store) sceGxmDepthStencilSurfaceSetForceStoreMode(&canvas_depth, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
                sceGxmDepthStencilSurfaceSetBackgroundDepth(&canvas_depth, 0.5f * d + kz_depth_place(turned));
                /* Store the same tiles the continuation might load, even if it grows. */
                if (sceGxmBeginScene(ctx, 0, to->canvases->rt, load || store ? NULL : &valid, NULL, NULL, color, &canvas_depth) != 0
                    && (rc = sceGxmBeginScene(ctx, 0, to->canvases->rt, NULL, NULL, NULL, color, &canvas_depth)) != 0) return rc;
                sceGxmSetViewport(ctx, place[0], place[0], place[1], -place[1], 0.5f, 0.5f);
                if (canvas->kind == 1u) {
                    if ((rc = alpha_pack_luts()) != 0) goto end;
                    if ((rc = canvas_copy_look(to, to->canvases->pixels[canvas->canvas], canvas, 0, &used)) != 0) goto end;
                } else if (canvas->kind == 2u && canvas->copy_from < plan->passes && plan->pass[canvas->copy_from].canvas < KZ_CANVASES) {
                    const KzPass *const src_p = &plan->pass[canvas->copy_from];
                    if ((rc = canvas_copy(to, to->canvases->pixels[src_p->canvas], src_p->x, canvas, packed, &used)) != 0) goto end;
                } else if (!canvas->keeps && (rc = fill(to, 0, 0, -1, NULL, canvas, &used)) != 0) goto end;
                /* The same stencil values are still possible after a split's force-load. */
                if (!load) { memset(&other_held, 0, sizeof other_held); other_held.can[0] = 1; side_cleared = 0; }
                now_held = &other_held;
                ++c->passes;
            } else {
                const int load = begun && (keep_depth || last_deep >= i);
                int store = keep_depth;
                for (uint32_t k = i; k < last_deep && !store; ++k) store = out->groups[k].count && beside(out, k) && !early(out, k); /* it is left again before that */
                sceGxmDepthStencilSurfaceSetForceLoadMode(&deep, load ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
                sceGxmDepthStencilSurfaceSetForceStoreMode(&deep, store ? SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
                c->deep += (uint32_t)load; ++c->mains;
                if ((rc = sceGxmBeginScene(ctx, 0, to->rt, NULL, NULL, NULL, surface[target], &deep)) != 0) return rc;
                sceGxmSetViewport(ctx, place[0], place[0], place[1], -place[1], 0.5f, 0.5f);
                if (!begun && to->fill && (rc = start(to, pixels[target], &used)) != 0) goto end;
                begun = 1;
                now_held = &held;
            }
            held_range[0] = held_range[1] = 0.5f;
            todo = ~0u; held_bone = held_bones = held_depth = held_cull = ~0u;
            held_scissor[0] = held_scissor[1] = held_stencil[0] = held_stencil[1] = ~0u;
            held_vp = NULL; held_fp = NULL; held_base = NULL; uniforms_there = lights_there = vectors_bound = 0;
        }
        const float *const mid = side ? all_half : half;
        uint32_t column = 0, row = 0;
        const KzPass *const from = plan && (g->asks & KZ_ASKS_VRAM) ? kz_plan_canvas_at(plan, g->aux - 1u, r, &column, &row) : NULL;
        const uint32_t own = !from && (side ? kz_plan_main(plan, g->aux - 1u, r) : cuts != 0u) && (g->asks & KZ_ASKS_VRAM) ? kz_own_picture(r, NULL) : 0u;
        if (from != was_from) { was_from = from; todo |= KZ_TEXTURE; } /* the same place, drawn on in between */
        if (side && (own > 2u || (own == 1u && !alpha_there && asks_stored(r)))) { ++c->skipped; continue; }
        if (cuts && !side && !again && new_scene(r, own, &dirty, made)) {
            ++made;
            if ((rc = end_scene(to, c, scene)) != 0) return rc;
#ifdef FOR_VITA3K_BUILD /* it reads textures from memory while the GPU still draws them */
            sceGxmFinish(ctx);
#endif
            target ^= 1;
            if (keep_depth) sceGxmDepthStencilSurfaceSetForceLoadMode(&deep, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
            if ((rc = sceGxmBeginScene(ctx, 0, to->rt, NULL, NULL, NULL, surface[target], &deep)) != 0) return rc;
            used = (used + 15u) & ~15u;
            sceGxmSetViewport(ctx, KZ_W / 2.0f, KZ_W / 2.0f, KZ_H / 2.0f, -(KZ_H / 2.0f), 0.5f, 0.5f);
            if ((rc = fill(to, 0, 255u, -1, pixels[target ^ 1], NULL, &used)) != 0) goto end;
            held_range[0] = held_range[1] = 0.5f;
            todo = ~0u; held_bone = held_bones = held_depth = held_cull = ~0u;
            held_scissor[0] = held_scissor[1] = held_stencil[0] = held_stencil[1] = ~0u;
            held_vp = NULL; held_fp = NULL; held_base = NULL; uniforms_there = lights_there = vectors_bound = 0;
        }
        const uint32_t transfers = e.transfer, writes = e.write;
        if (to->timed && ((e.write < mem->write_count && mem->writes[e.write].at / 4u <= g->at) || (e.transfer < stats->transfers && out->transfers[e.transfer].at < g->at))) {
            const uint64_t a = sceKernelGetProcessTimeWide();
            events_until(&e, g->at);
            c->us_replay += (uint32_t)(sceKernelGetProcessTimeWide() - a);
        } else events_until(&e, g->at);
        uint32_t left = 0;
        const uint8_t *base = g->kind != KZ_TRIANGLES ? out->corner + g->base : kz_there(out, mem->ram, mem->ram_bytes, KZ_RAM_BASE, g->base, &left);
        if (!base) { ++c->skipped; ++c->no_vertices; continue; }

        const uint64_t began = to->timed ? sceKernelGetProcessTimeWide() : 0;
        const int some = g->near_end && (g->near || g->near_end < g->count || g->clears);
        const int straight = g->vtype >> 23 & 1u ? flat : g->kind != KZ_LINES && g->kind != KZ_SPRITES && (!g->near_end || some);
        const int cut = !(g->vtype >> 23 & 1u) && g->kind != KZ_LINES && g->kind != KZ_SPRITES && g->near_end;
        if (cut != v.cut) { v.cut = (uint8_t)cut; todo |= KZ_VERTEX; }
        if (straight != flat) {
            flat = straight;
            todo |= KZ_VERTEX | ((r[0x1e] & 1u) && (r[0xc8] & 3u) == 2u ? KZ_PIXEL : 0u);
        }
        const int new_pixel = (todo & KZ_PIXEL) || ((todo & KZ_TEXTURE) && (own || from || was_own || p.own)) /* which channel it takes is part of the program's numbers */ || p.clear_stencil /* its value is in the vertices */ || p.held || p.brighter || p.twice || p.apart || p.split /* their last pass was special */ || (p.material && (todo & KZ_VERTEX));
        if (new_pixel) {
            kz_render_at[1] = 7;
            ++c->states;
            /* A state that is there once comes up again: what follows from it is known. */
            Looked *const known = &R.looked[(g->state >> 2 ^ g->state >> 9 ^ g->kind) & (LOOKED - 1u)];
            if (known->scene != R.scene || known->state != g->state || known->kind != g->kind) {
                kz_pixel(r, g->kind, &known->p);
                known->scene = R.scene; known->state = g->state; known->kind = g->kind;
            }
            p = known->p;
            if (KZ_TRYING(KZ_TRY_NO_FOG)) p.fog = 0;
            if (KZ_TRYING(KZ_TRY_NO_TEXTURE)) p.func = p.tcc = p.textured = p.lod = p.key = p.own = 0;
            if (KZ_TRYING(KZ_TRY_NOTHING) || (!side && KZ_TRYING(p.op ? KZ_TRY_NO_BLENDED : KZ_TRY_NO_OPAQUE) && !p.clear)) p.nothing = 1;
            /* `again` counts in twos: a value of the stored alpha or the like, and whether what is there has been multiplied already. */
            const uint32_t turn = again >> 1;
            if (p.held) {
                if (!again && held_values(now_held, &p)) p.missing |= KZ_MISS_DST_ALPHA;
                const int stores = p.stencil && p.s_write && (p.s_fail | p.s_zfail | p.s_pass);
                if (turn < now_held->passes) {
                    kz_pixel_held(r, g->kind, p.s_full ? (float)now_held->pass[turn] / (float)p.s_full : 0.0f, &p);
                    p.stencil = p.s_full != 0u; p.s_func = 2u; p.s_ref = now_held->pass[turn]; p.s_mask = p.s_full; p.s_write = 0;
                    if (stores) p.depth_write = 0;
                } else p.write_r = p.write_g = p.write_b = p.twice = p.apart = 0;
                if (turn + 1u < now_held->passes + (uint32_t)stores) pass = 2u * turn + 2u;
                todo |= KZ_PIXEL;
            } else if (g->count <= 96u && (g->vtype >> 2 & 7u) && kz_brightens(r, &p)) {
                const uint32_t color = vertex_color(base + (uint32_t)out->index[g->first] * g->step, g->vtype);
                uint32_t k = 1;
                while (k < g->count && vertex_color(base + (uint32_t)out->index[g->first + k] * g->step, g->vtype) == color) ++k;
                if (k == g->count) kz_brighter(color, &p);
            }
            if (p.brighter && !turn) pass = 2u;
            else if (p.brighter) {
                memcpy(p.uniform[2], p.more, sizeof p.more);
                p.uniform[2][3] = p.uniform[3][0] = p.uniform[3][2] = p.uniform[3][3] = 0.0f; p.uniform[3][1] = 1.0f;
            }
            if (from) {
                p.own = 0; from_alpha = 0;
                if ((r[0xc3] & 15u) >= 4u) {
                    const int bl = kz_beside_look(from->psm, from->stride, r, p.uniform[7]);
                    if (!bl || (p.func != 1u && p.func != 4u) || p.fog || p.key) { p.missing |= KZ_MISS_OWN_PICTURE; p.nothing = 1; }
                    else { p.own = 2; p.lod = 0; from_alpha = (bl == 3); }
                }
            } else {
                from_alpha = 0;
                if (!own) p.own = 0;
                else if (own >= 2u && !p.own) p.nothing = 1;
            }
            /* The GE cuts what it mixes from four texels to whole steps too. In a glow, scaled down
             * and up again round after round, that adds up. */
            if (side && p.textured && !p.own && !p.held && !p.clear && (r[0xc6] & 0x101u) && (p.op == KZ_OP_NONE || p.op == KZ_OP_ADD)) {
                if (!p.fix) {
                    p.fix = 1; p.uniform[2][0] = p.uniform[2][1] = p.uniform[2][2] = p.uniform[3][0] = 1.0f;
                    p.uniform[2][3] = p.uniform[3][1] = p.uniform[3][2] = p.uniform[3][3] = 0.0f;
                }
                p.uniform[3][3] += 0.4f / 255.0f;
            }
            if (p.split) { /* channel by channel */
                if (turn < 2u) { pass = 2u * turn + 2u; p.depth_write = p.s_write = 0; }
                p.write_r &= turn == 0u; p.write_g &= turn == 1u; p.write_b &= turn == 2u;
                p.uniform[3][1] = p.part[turn];
            }
            if (p.apart && !(again & 1u)) {
                pass = again + 1u;
                p.fix = 0; p.op = KZ_OP_ADD; p.src = KZ_F_ZERO; p.dst = p.apart;
                p.depth_write = p.s_write = 0;
            }
            if (p.twice && !(again & 1u)) {
                pass = again + 1u;
                memset(p.uniform[2], 0, 16);
                p.uniform[3][0] = p.over[0]; p.uniform[3][1] = p.over[1]; p.uniform[3][2] = 1.0f; p.uniform[3][3] = 0.0f;
                p.fix = 1; p.op = KZ_OP_ADD; p.src = KZ_F_DST_COLOR; p.dst = KZ_F_ONE;
                p.depth_write = p.s_write = 0;
            }
            if (p.own == 3u) { p.uniform[7][0] *= 2.0f; p.uniform[7][3] = -p.uniform[7][0] * kz_depth_place(turned); } /* as kz_depth() places it */
            if (p.lod && p.uniform[4][1] != 0.0f) p.uniform[4][1] = flat ? -1.0f : 1.0f; /* it gets 1 / w */
            c->missing |= p.missing;
            if (side) p.alpha = p.clear_stencil ? 2u : 1u;
            if (side) p.clip = ((p.left + canvas->x) | p.top) & 31u || (p.right + 1u + canvas->x < KZ_CANVAS_W && (p.right + 1u + canvas->x) & 31u) || (p.bottom < 271u && (p.bottom + 1u) & 31u);
            else if (shrunk != ~0u && i < shrunk) p.clip = p.left | p.top || (float)(p.right + 1u) < 2.0f * half[0] || (float)(p.bottom + 1u) < 2.0f * half[1];
        }
        held_kind = g->kind; held_vtype = g->vtype;
        if (p.nothing) continue; /* its changes wait for the next one that draws */
        if (new_pixel) {
            int uniforms = 0;
            const SceGxmFragmentProgram *fp = fragment(&p, &uniforms, &rc);
            if (!fp) goto end;
            if (fp != held_fp) { sceGxmSetFragmentProgram(ctx, fp); held_fp = fp; uniforms_there = 0; ++c->fragment_programs; }
            if (uniforms && !(uniforms_there && !kz_other(held_uniform, p.uniform, sizeof held_uniform / 4u))) {
                if ((rc = pixel_uniforms(ctx, &p, (const float (*)[4])p.uniform)) != 0) goto end;
                memcpy(held_uniform, p.uniform, sizeof held_uniform);
                uniforms_there = 1;
            }
            const uint32_t func = kz_depth_func(r, &p, g->vtype), same = func != p.depth_func; /* "equal": the depth there is its own */
            const uint32_t writes_depth = p.depth_write && !same, d = func | writes_depth << 3 | same << 4;
            if (d != held_depth) {
                sceGxmSetFrontDepthFunc(ctx, depth[func]);
                todo |= KZ_VERTEX; /* which way its lead goes */
                sceGxmSetFrontDepthWriteEnable(ctx, writes_depth ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
                held_depth = d;
            }
            if (p.cull != held_cull) {
                sceGxmSetCullMode(ctx, p.cull == 0u ? SCE_GXM_CULL_NONE : p.cull == 1u ? SCE_GXM_CULL_CW : SCE_GXM_CULL_CCW);
                held_cull = p.cull;
            }
            const uint32_t sc[2] = { p.left | (uint32_t)p.top << 16, p.right | (uint32_t)p.bottom << 16 };
            if (sc[0] != held_scissor[0] || sc[1] != held_scissor[1]) {
                const float x = place[0] / mid[0], y = place[1] / mid[1];
                const uint32_t aside = side ? canvas->x : 0u, most_x = side ? KZ_CANVAS_W : KZ_W, most_y = side ? KZ_CANVAS_H : KZ_H;
                const uint32_t right = aside + (uint32_t)((float)(p.right + 1u) * x + 0.99f), bottom = (uint32_t)((float)(p.bottom + 1u) * y + 0.99f);
                sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, aside + (uint32_t)((float)p.left * x), (uint32_t)((float)p.top * y), (right > most_x ? most_x : right) - 1u, (bottom > most_y ? most_y : bottom) - 1u);
                if (!side && KZ_TRYING(KZ_TRY_NO_PIXELS)) sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, 31, 31);
                held_scissor[0] = sc[0]; held_scissor[1] = sc[1];
                ++c->scissors;
            }
            uint32_t ref = p.s_ref, st[2] = { 1u, 0u }; /* always, nothing written */
            if (p.clear_stencil) { st[0] = 1u | 0xffu << 8 | 0xffu << 16; st[1] = 2u | 2u << 4 | 2u << 8; ref = vertex_alpha(base + (uint32_t)out->index[g->first] * g->step, g->vtype, r[0x58]) >> (p.s_full == 1u ? 7u : p.s_full == 15u ? 4u : 0u); }
            else if (p.stencil) { st[0] = p.s_func | (uint32_t)p.s_mask << 8 | (uint32_t)p.s_write << 16; st[1] = p.s_fail | (uint32_t)p.s_zfail << 4 | (uint32_t)p.s_pass << 8; }
            else ref = 0;
            if (!pass && reads_alpha) held_after(now_held, &p, ref);
            if (!pass && side && p.clear_stencil) side_cleared = 1;
            st[1] |= ref << 16;
            if (st[0] != held_stencil[0] || st[1] != held_stencil[1]) {
                sceGxmSetFrontStencilFunc(ctx, stencil[st[0] & 7u], ops[st[1] & 7u], ops[st[1] >> 4 & 7u], ops[st[1] >> 8 & 7u], (uint8_t)(st[0] >> 8), (uint8_t)(st[0] >> 16));
                sceGxmSetFrontStencilRef(ctx, ref);
                held_stencil[0] = st[0]; held_stencil[1] = st[1];
            }
        }
        if (to->timed) c->us_pixel += (uint32_t)(sceKernelGetProcessTimeWide() - began);
        if (p.textured && ((todo & KZ_TEXTURE) || e.transfer != transfers || e.write != writes)) {
            const uint64_t a = to->timed ? sceKernelGetProcessTimeWide() : 0;
            SceGxmTexture t;
            kz_render_at[1] = 2;
            const int bad = p.own == 3u && own ? depth_texture(&deep, &t) : from ? canvas_texture(to->canvases->pixels[from->canvas], column, row, r, from_alpha, packed_5551 && from->psm == 1u, scale, &t) : own ? picture_texture(pixels[side ? target : target ^ 1], p.own == 2u ? 0u : r[0xc6], side && alpha_there, &t) : texture(&e, r, to->check | (plan && (g->asks & KZ_ASKS_VRAM) && kz_plan_stayed(plan, g->aux - 1u, r) ? 4 : 0), &t);
            if (p.own >= 2u && (own || from)) {
                SceGxmTexture colors;
                uint32_t *data = NULL;
                const int no = palette(&e, r, 7u, 1u, &data);
                if (no) KZ_FAIL(-30 + no);
                /* A CLUT8 byte read of a 16-bit side picture whose palette repeats every 32 entries reads the lower byte (R[4..0]). */
                if (p.own == 2u && from && (r[0xc3] & 15u) == 5u && from->psm <= 1u && !memcmp(data, data + 32, 224u * 4u)) {
                    p.uniform[7][0] = 31.0f / 256.0f; p.uniform[7][1] = 0.0f; p.uniform[7][2] = 0.0f; p.uniform[7][3] = 0.5f / 256.0f;
                    if ((rc = pixel_uniforms(ctx, &p, (const float (*)[4])p.uniform)) != 0) goto end;
                    memcpy(held_uniform, p.uniform, sizeof held_uniform);
                    uniforms_there = 1;
                }
                if ((rc = sceGxmTextureInitLinear(&colors, data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 256, 1, 0)) != 0) goto end;
                if (p.own == 3u) sceGxmTextureSetUAddrMode(&colors, SCE_GXM_TEXTURE_ADDR_REPEAT);
                sceGxmSetFragmentTexture(ctx, 1, &colors);
            }
            if (own || from || was_own) todo |= KZ_VERTEX;
            was_own = own || from;
            if (bad == -1 || bad == -8) { ++c->skipped; ++c->no_texture; todo |= KZ_PIXEL | KZ_TEXTURE; continue; } /* outside what was recorded */
            if (bad) KZ_FAIL(-30 + bad);
            sceGxmSetFragmentTexture(ctx, 0, &t);
            todo &= ~(uint32_t)KZ_TEXTURE;
            ++c->textures;
            kz_render_at[1] = 1;
            if (to->timed) c->us_texture += (uint32_t)(sceKernelGetProcessTimeWide() - a);
        }
        const uint32_t end = kz_depth_end(r, &p, g->vtype, base, g->step, out->index + g->first, g->count);
        if (end != was_end) todo |= KZ_VERTEX;
        was_end = end;
        if (todo & (KZ_VERTEX | KZ_WORLD | KZ_VIEW | KZ_PROJ | KZ_TGEN)) {
            const uint64_t a = to->timed ? sceKernelGetProcessTimeWide() : 0;
            kz_render_at[1] = 5;
            v.turned = turned; v.half[0] = mid[0]; v.half[1] = mid[1]; v.late = kz_late(r, &p, g->vtype, i, stats->groups);
            kz_vertex(r, out->pool + g->matrices, &p, &v);
            v.draw[9][1] = flat ? 1.0f : 0.0f;
            if (own) picture_coordinates(r, &v);
            else if (from) for (int k = 0; k < 2; ++k) { v.draw[6][k] *= scale[k]; v.draw[6][2 + k] = v.draw[6][2 + k] * scale[k] + (k ? 0.0f : scale[2]); }
            if (end) { v.draw[2][2] = 0.0f; v.draw[2][3] = end == 1u ? -1.0f : 1.0f; v.depth[0] = v.depth[1] = 0.5f; }
            if (v.depth[0] != held_range[0] || v.depth[1] != held_range[1]) {
                sceGxmSetViewport(ctx, place[0] + (side ? (float)canvas->x : 0.0f), place[0], place[1], -place[1], v.depth[0], v.depth[1]);
                memcpy(held_range, v.depth, sizeof held_range);
            }
            if (used + v.draw_vectors * 16u + v.light_vectors * 16u > to->uniform_bytes) KZ_FAIL(-24);
            /* Often only the depth's place or a state without a part in it has changed: that memory is slow to write. */
            if (!vectors || v.draw_vectors > held_vectors || kz_other(held_draw, v.draw, v.draw_vectors * 4u)) {
                memcpy(held_draw, v.draw, v.draw_vectors * 16u);
                held_vectors = v.draw_vectors;
                memcpy(to->uniforms + used, v.draw, v.draw_vectors * 16u);
                vectors = to->uniforms + used;
                sceGxmSetVertexUniformBuffer(ctx, 0, vectors);
                vectors_bound = 1;
                used += v.draw_vectors * 16u;
            } else if (!vectors_bound) {
                sceGxmSetVertexUniformBuffer(ctx, 0, vectors);
                vectors_bound = 1;
            }
            if (v.lights && !(v.same_light && lights_there)) {
                memcpy(to->uniforms + used, v.light, v.light_vectors * 16u);
                sceGxmSetVertexUniformBuffer(ctx, 2, to->uniforms + used);
                used += v.light_vectors * 16u;
                lights_there = 1;
            }
            if (to->timed) c->us_vertex += (uint32_t)(sceKernelGetProcessTimeWide() - a);
        }
        uint32_t vtype = g->vtype, step = g->step;
        int screen = 0;
        if (g->kind == KZ_LINES || (g->kind == KZ_SPRITES && !(vtype >> 23 & 1u))) {
            used = (used + 15u) & ~15u;
            const uint32_t bytes = kz_corners(g->kind, (const float (*)[4])v.draw, g->vtype, g->size, base, g->count / 6u, to->uniforms + used, used < to->uniform_bytes ? to->uniform_bytes - used : 0u, &vtype, &step, &screen);
            if (!bytes) { ++c->skipped; ++c->no_corners; todo |= KZ_VERTEX; continue; }
            base = to->uniforms + used;
            used = (used + bytes + 15u) & ~15u;
            /* Their positions are floats now, and through mode's needs no turn of the depth any more. */
            const uint32_t all = v.draw_vectors * 16u;
            if (screen || (vtype >> 7 & 3u) != (g->vtype >> 7 & 3u)) {
                if (used + all > to->uniform_bytes) KZ_FAIL(-24);
                float (*d)[4] = (float (*)[4])(void *)(to->uniforms + used);
                memcpy(d, v.draw, all);
                d[5][3] = 1.0f; d[7][3] = 0.0f;
                if (screen) {
                    memset(d, 0, 64);
                    for (int k = 0; k < 4; ++k) d[k][k] = 1.0f;
                    d[4][0] = d[4][1] = d[4][2] = 0.0f; d[4][3] = 1.0f;
                }
                sceGxmSetVertexUniformBuffer(ctx, 0, d);
                vectors_bound = 0;
                used += all;
                screen = 2;
            }
        }
        kz_render_at[1] = 6;
        const Vertex *vp = vertex(vtype, step, &v, &rc);
        if (!vp) goto end;
        if (vp->vp != held_vp) { sceGxmSetVertexProgram(ctx, vp->vp); held_vp = vp->vp; ++c->vertex_programs; }
        if (g->bone != held_bone || (g->changed & KZ_BONE) || held_bones != v.bones * 16u + g->bones) {
            const uint32_t bytes = v.bones * 48u;
            float bones[24][4];
            if (used + bytes > to->uniform_bytes) KZ_FAIL(-24);
            kz_bones(out->pool + g->bone, g->bones, v.bones, bones);
            memcpy(to->uniforms + used, bones, bytes);
            sceGxmSetVertexUniformBuffer(ctx, 1, to->uniforms + used);
            used += bytes;
            held_bone = g->bone; held_bones = v.bones * 16u + g->bones;
        }
        todo &= KZ_TEXTURE; /* waits as long as nothing is textured */
        if (screen) todo |= KZ_VERTEX; /* these uniforms were for this group alone */
        kz_render_at[1] = 3;
        if (base != held_base) {
            if ((rc = sceGxmSetVertexStream(ctx, 0, base)) != 0) goto end;
            held_base = base; ++c->streams;
        }
        const uint64_t drawn = to->timed ? sceKernelGetProcessTimeWide() : 0;
        if (flat && some && !(g->vtype >> 23 & 1u)) {
            /* In their order: those the near plane cuts with GXM's perspective, the others without. */
            const uint32_t all = v.draw_vectors * 16u;
            const uint32_t parts = 2u * g->clears + 3u;
            uint32_t begin = 0;
            if (used + all > to->uniform_bytes) KZ_FAIL(-24);
            float (*d)[4] = (float (*)[4])(void *)(to->uniforms + used);
            memcpy(d, v.draw, all);
            d[9][1] = 0.0f;
            used += all;
            const int far = p.lod && p.uniform[4][1] != 0.0f; /* the level goes by the distance */
            for (uint32_t k = 0; k < parts; ++k) {
                const uint32_t start = begin, end = !k ? g->near : k == parts - 1u ? g->count : k == parts - 2u ? g->near_end : 3u * out->clears->run[g->clear + (k - 1u) / 2u][(k - 1u) & 1u];
                begin = end;
                if (start == end) continue;
                if (k) {
                    sceGxmSetVertexUniformBuffer(ctx, 0, k & 1u ? (const void *)d : vectors);
                    vectors_bound = !(k & 1u);
                }
                if (k && far) {
                    p.uniform[4][1] = k & 1u ? 1.0f : -1.0f;
                    if ((rc = pixel_uniforms(ctx, &p, (const float (*)[4])p.uniform)) != 0) goto end;
                }
                if ((rc = sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, out->index + g->first + start, end - start)) != 0) goto end;
                ++c->draws;
            }
            --c->draws; /* counted once more below */
        } else if ((rc = sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, out->index + g->first, g->count)) != 0) goto end;
        if (to->timed) c->us_draw += (uint32_t)(sceKernelGetProcessTimeWide() - drawn);
        ++c->draws;
    }
end:;
    if (!begun && !rc) { /* nothing of the main picture could be drawn */
        if (scene != ~0u && (rc = end_scene(to, c, scene)) != 0) return rc;
        if ((rc = sceGxmBeginScene(ctx, 0, to->rt, NULL, NULL, NULL, surface[target], &deep)) != 0) return rc;
        sceGxmSetViewport(ctx, KZ_W / 2.0f, KZ_W / 2.0f, KZ_H / 2.0f, -(KZ_H / 2.0f), 0.5f, 0.5f);
        rc = start(to, pixels[target], &used);
    }
    /* The GE cuts every color it writes to the 16 bits of its buffer, and the display makes the most
     * of what is left: dark parts end up darker, bright ones don't. Cut here for real there would be
     * stripes; so the whole picture gets what is lost on average (measured on 170 recordings). Not
     * over what was there before the list: that would lose it once more each time. */
    uint32_t shown_psm = 3u;
    for (uint32_t i = stats->groups; i--; ) if (out->groups[i].count && !beside(out, i)) { shown_psm = out->pool[out->groups[i].state + 0xd2u] & 3u; break; }
    if (!rc && begun && !scene && !to->fill && shown_psm < 3u) {
        static const uint32_t lost[3] = { 0x040304u, 0x050505u, 0x080808u };
        sceGxmSetViewport(ctx, KZ_W / 2.0f, KZ_W / 2.0f, KZ_H / 2.0f, -(KZ_H / 2.0f), 0.5f, 0.5f);
        rc = fill(to, lost[shown_psm], 255u, CUT, NULL, NULL, &used);
    }
    kz_render_at[1] = 4;
    if (c->scenes < KZ_SCENES) { c->scene_is[c->scenes] = 0; c->gave[c->scenes] = (uint32_t)sceKernelGetProcessTimeWide(); }
    ++c->scenes;
    const int ended = sceGxmEndScene(ctx, to->vertex_note, to->fragment_note);
    c->uniform_bytes = used;
    kz_render_at[1] = 0;
    return rc ? rc : ended;
}

/* ---- what a draw costs ---- */

/* `n` draws of nothing in a scene of their own, and the time to issue them: `kind` says what is
 * set again before each. Bits: 1 vertex stream, 2 vertex uniforms, 4 pixel uniforms, 8 texture,
 * 16 depth function; 32: the draw is a precomputed one, made each time; 64: made once;
 * 128: the uniforms and the texture go into precomputed states, made each time. */
int kz_render_draw_cost(const KzTarget *to, uint32_t kind, uint32_t n, uint32_t *us) {
    SceGxmContext *ctx = to->ctx;
    int rc = sceGxmBeginScene(ctx, 0, to->rt, NULL, NULL, NULL, to->color, to->depth);
    if (rc) return rc;
    sceGxmSetFrontFragmentProgramEnable(ctx, SCE_GXM_FRAGMENT_PROGRAM_ENABLED);
    sceGxmSetTwoSidedEnable(ctx, SCE_GXM_TWO_SIDED_DISABLED);
    sceGxmSetViewport(ctx, KZ_W / 2.0f, KZ_W / 2.0f, KZ_H / 2.0f, -(KZ_H / 2.0f), 0.5f, 0.5f);
    uint32_t used = 0;
    SceGxmTexture t[2];
    uint8_t *const u = to->uniforms; /* fill() put its vertex uniforms first, then its vertices */
    if ((rc = fill(to, 0, 255u, -1, to->other_pixels, NULL, &used)) != 0 || (rc = picture_texture(to->other_pixels, 0, 0, &t[0])) != 0) goto end;
    t[1] = t[0];
    sceGxmTextureSetMinFilter(&t[1], SCE_GXM_TEXTURE_FILTER_POINT);
    used = (used + 63u) & ~63u;
    memcpy(u + used, u, used); /* the same once more, to go to and fro */
    const uint32_t half = used;
    uint8_t *const nothing = u + 2u * half; /* indices of an empty triangle */
    memset(nothing, 0, 64);
    const uint32_t draw_bytes = (sceGxmGetPrecomputedDrawSize(R.fill_vp) + 63u) & ~63u, vertex_bytes = (sceGxmGetPrecomputedVertexStateSize(R.fill_vp) + 63u) & ~63u;
    const uint32_t pixel_bytes = (sceGxmGetPrecomputedFragmentStateSize(R.fill_fp) + 63u) & ~63u, each = draw_bytes + vertex_bytes + pixel_bytes + 128u;
    uint8_t *room = nothing + 64;
    if (2u * half + 64u + n * each > to->uniform_bytes) { rc = -24; goto end; }
    SceGxmPrecomputedDraw draw;
    SceGxmPrecomputedVertexState vertices;
    SceGxmPrecomputedFragmentState pixels;
    if (kind & 64u) {
        if ((rc = sceGxmPrecomputedDrawInit(&draw, R.fill_vp, room)) != 0) goto end;
        sceGxmPrecomputedDrawSetVertexStream(&draw, 0, u);
        sceGxmPrecomputedDrawSetParams(&draw, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, nothing, 3);
        room += draw_bytes;
    }
    const uint64_t a = sceKernelGetProcessTimeWide();
    for (uint32_t i = 0; i < n && !rc; ++i) {
        uint8_t *const from = u + (i & 1u) * half;
        if (kind & 1u) sceGxmSetVertexStream(ctx, 0, from);
        if (kind & 128u) {
            const void *buffer[2] = { from, u };
            rc = sceGxmPrecomputedVertexStateInit(&vertices, R.fill_vp, room);
            if (!rc) rc = sceGxmPrecomputedVertexStateSetUniformBuffer(&vertices, 0, buffer[0]);
            if (!rc) rc = sceGxmPrecomputedVertexStateSetUniformBuffer(&vertices, 1, buffer[1]);
            if (!rc) rc = sceGxmPrecomputedFragmentStateInit(&pixels, R.fill_fp, room + vertex_bytes);
            if (!rc) rc = sceGxmPrecomputedFragmentStateSetTexture(&pixels, 0, &t[i & 1u]);
            memset(room + vertex_bytes + pixel_bytes, 0, 128);
            sceGxmPrecomputedFragmentStateSetDefaultUniformBuffer(&pixels, room + vertex_bytes + pixel_bytes);
            sceGxmSetPrecomputedVertexState(ctx, &vertices);
            sceGxmSetPrecomputedFragmentState(ctx, &pixels);
            room += vertex_bytes + pixel_bytes + 128u;
        } else {
            if (kind & 2u) sceGxmSetVertexUniformBuffer(ctx, 0, from);
            if (kind & 4u) {
                void *p = NULL;
                rc = sceGxmReserveFragmentDefaultUniformBuffer(ctx, &p);
                if (!rc && p) memset(p, 0, 64);
            }
            if (kind & 8u) sceGxmSetFragmentTexture(ctx, 0, &t[i & 1u]);
        }
        if (kind & 16u) sceGxmSetFrontDepthFunc(ctx, i & 1u ? SCE_GXM_DEPTH_FUNC_ALWAYS : SCE_GXM_DEPTH_FUNC_GREATER_EQUAL);
        if (rc) break;
        if (kind & 32u) {
            if ((rc = sceGxmPrecomputedDrawInit(&draw, R.fill_vp, room)) != 0) break;
            sceGxmPrecomputedDrawSetVertexStream(&draw, 0, from);
            sceGxmPrecomputedDrawSetParams(&draw, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, nothing, 3);
            room += draw_bytes;
        }
        rc = kind & 96u ? sceGxmDrawPrecomputed(ctx, &draw) : sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, nothing, 3);
    }
    *us = (uint32_t)(sceKernelGetProcessTimeWide() - a);
    if (kind & 128u) { sceGxmSetPrecomputedVertexState(ctx, NULL); sceGxmSetPrecomputedFragmentState(ctx, NULL); }
end:;
    const int ended = sceGxmEndScene(ctx, to->vertex_note, to->fragment_note);
    return rc ? rc : ended;
}

#ifdef KZ_LIVE_LIBC
/* One opaque picture over the scene that is begun. */
int kz_try_fill(SceGxmContext *ctx) {
    static uint8_t *room;
    if (!room && !(room = kz_try_room)) return -1;
    const KzTarget to = { .ctx = ctx, .uniforms = room, .uniform_bytes = 4096 };
    uint32_t used = 0;
    sceGxmSetFrontFragmentProgramEnable(ctx, SCE_GXM_FRAGMENT_PROGRAM_ENABLED);
    sceGxmSetTwoSidedEnable(ctx, SCE_GXM_TWO_SIDED_DISABLED);
    sceGxmSetViewport(ctx, KZ_W / 2.0f, KZ_W / 2.0f, KZ_H / 2.0f, -(KZ_H / 2.0f), 0.5f, 0.5f);
    return fill(&to, 0xff102030u, 255u, -1, NULL, NULL, &used);
}
#endif
