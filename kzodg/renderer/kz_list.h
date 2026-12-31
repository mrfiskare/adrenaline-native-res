/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Follows a running game's display lists and writes what the GE executes as one flat
 * list, the kind kz_group() reads: no jumps, calls or origins are left, and vertex and
 * index addresses are whole ones (OFFSET is 0, BASE holds only their upper bits).
 * The rules are those of the reference renderer (core/src/display_list.rs). */
#ifndef KZODG_LIST_H
#define KZODG_LIST_H

#include "kz_keep.h"

enum { KZ_CALLS = 32, KZ_LOOK = 64 /* words read at once */, KZ_LINE = 64, KZ_LINES_NEAR = 64 /* bytes, and how many such: see kz_line() */ };
typedef enum { KZ_STALLED = 0, KZ_FINISHED, KZ_PAUSED, KZ_BAD_ADDRESS, KZ_NO_ROOM, KZ_TOO_LONG } KzWalk;

typedef struct {
    uint32_t pc, stall;          /* stall 0: none */
    uint32_t offset;
    uint32_t depth, plain_depth; /* plain_depth: calls since the last signal call; the GE nests only two */
    struct { uint32_t pc, offset, base, plain_depth; uint8_t signal; } from[KZ_CALLS];
    uint8_t pausing, paused, saved;
    uint32_t context;            /* where the GE keeps its state while this list runs; 0: nowhere */
} KzList;

/* What the GE holds when a list goes on from the one before. A flat list starts with it,
 * so that it can be read by itself, whatever lists were left out before it. */
typedef struct {
    uint32_t regs[256];          /* the last command word of each kind, 0: none yet */
    uint32_t clut[2];            /* the CLUT address commands when it was last loaded */
    uint32_t at[5], world[12], view[12], proj[16], tgen[12], bone[96]; /* at: where matrix data goes next, in that order */
} KzGe;

typedef struct { uint32_t address, words[3]; } KzCalled; /* a list on the game's stack, as it was */

typedef struct {                 /* belongs to the GE, not to one list */
    KzGe *ge;                    /* or NULL: nobody asks for it */
    const KzCalled *called; uint32_t calleds;
    uint32_t base;
    uint32_t told;               /* the BASE that is in the flat list; ~0: none */
    uint32_t *out, words, room;
    KzKeep *keep;                /* or NULL: a recording, whose memory stays as it is */
    uint32_t vaddr, iaddr;       /* with `keep`: the GE's, */
    uint32_t told_v, told_i;     /* and where who reads the flat list has them; ~0: nowhere */
    uint32_t vtype, size, it;    /* the last draw's format */
    struct KzTexWatch *watch;       /* or NULL: what the textures read when the list was taken */
} KzFlat;

/* A game that has just loaded something may load on over what its picture was made of, right after
 * the GE is done with it. We draw later: these are looked at again then. */
enum { KZ_WATCHED = 300 };
typedef struct KzTexWatch { uint32_t n, last; struct { uint32_t a, bytes, sample; } of[KZ_WATCHED]; } KzTexWatch;
static inline void kz_tex_watch(KzTexWatch *w, const uint32_t *r, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes) {
    static const uint8_t bits[16] = { 16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8 };
    const uint32_t a = (r[0xa0] & 0xfffff0u) | (r[0xa8] & 0x0f0000u) << 8, off = a - ram_base, wide = r[0xa8] & 0x7ffu, high = r[0xb8] >> 8 & 15u;
    if (a == w->last || w->n == KZ_WATCHED) return;
    w->last = a;
    const uint32_t bytes = (wide * bits[r[0xc3] & 15u] >> 3) << (high < 9u ? high : 9u);
    if (a < ram_base || !bytes || off > ram_bytes || bytes > ram_bytes - off) return;
    for (uint32_t i = w->n > 16u ? w->n - 16u : 0u; i < w->n; ++i) if (w->of[i].a == a) return;
    w->of[w->n].a = a; w->of[w->n].bytes = bytes; w->of[w->n++].sample = kz_keep_sample(ram + off, bytes, 12u);
}
/* How many read otherwise now; `first`: one of them. */
static inline uint32_t kz_tex_watch_changed(const KzTexWatch *w, const uint8_t *ram, uint32_t ram_base, uint32_t *first) {
    uint32_t changed = 0;
    for (uint32_t i = 0; i < w->n && i < KZ_WATCHED; ++i)
        if (kz_keep_sample(ram + (w->of[i].a - ram_base), w->of[i].bytes, 12u) != w->of[i].sample && !changed++) *first = w->of[i].a;
    return changed;
}

static inline void kz_list_start(KzList *l, uint32_t address, uint32_t stall) {
    memset(l, 0, sizeof *l);
    l->pc = address & 0x0fffffffu; l->stall = stall & 0x0fffffffu;
}
/* A new flat list. The GE's BASE goes on. */
static inline void kz_flat_start(KzFlat *f, uint32_t *out, uint32_t room) {
    f->out = out; f->room = room; f->words = 0; f->told = f->told_v = f->told_i = ~0u;
    if (room) out[f->words++] = 0x13000000u;
}

static inline const uint32_t *kz_list_words(uint32_t at, uint32_t n, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes) {
    const uint32_t off = at - ram_base;
    return at < ram_base || (at & 3u) || off > ram_bytes || n * 4u > ram_bytes - off ? NULL : (const uint32_t *)(const void *)(ram + off);
}

static inline uint32_t kz_ge_size(uint32_t op) { return op == 0x2bu ? 96u : op == 0x3fu ? 16u : 12u; }
/* Where the numbers of a matrix's data command go, and `at` which of them is next. */
static inline uint32_t *kz_ge_place(KzGe *g, uint32_t op, uint32_t **at) {
    const uint32_t k = op == 0x2bu ? 4u : (op - 0x3bu) >> 1;
    *at = &g->at[k];
    return k == 4u ? g->bone : k == 0u ? g->world : k == 1u ? g->view : k == 2u ? g->proj : g->tgen;
}
static inline void kz_ge_matrix(KzGe *g, uint32_t op, uint32_t word) {
    if (op == 0xc4u) { g->clut[0] = g->regs[0xb0]; g->clut[1] = g->regs[0xb1]; g->regs[op] = word; return; }
    static const uint8_t which[] = { 4, 4, 0, 0, 1, 1, 2, 2, 3, 3 }, sizes[] = { 12, 12, 16, 12, 96 }, mask[] = { 15, 15, 31, 15, 127 };
    const uint32_t k = which[op < 0x3au ? op - 0x2au : op - 0x38u];
    uint32_t *const m[] = { g->world, g->view, g->proj, g->tgen, g->bone };
    if (!(op & 1u)) { g->at[k] = word & mask[k]; if (g->at[k] > sizes[k]) g->at[k] = sizes[k]; } /* behind the end nothing is written */
    else if (g->at[k] < sizes[k]) m[k][g->at[k]++] = word & 0xffffffu;
}
/* Whether a register's command may simply be given again. */
static inline int kz_ge_plain(uint32_t op) {
    return (op == 0x12u || op > 0x14u) && op != 0x2au && op != 0x2bu && (op < 0x3au || op > 0x41u) && op != 0xc4u && op != 0xcbu && op != 0xccu && op != 0xeau && op < 0xf0u;
}
enum { KZ_GE_WORDS = 256 + 160 };
/* The commands that bring the GE to `g`. */
static inline void kz_ge_words(const KzGe *g, KzFlat *f) {
    if (f->words + KZ_GE_WORDS > f->room) return;
    uint32_t *out = f->out + f->words, n = 0;
#define KZ_GE_MATRIX(m, op) do { out[n++] = (uint32_t)(op) << 24; for (uint32_t i = 0; i < sizeof (m) / 4u; ++i) out[n++] = (uint32_t)(op + 1) << 24 | (m)[i]; \
        if (g->at[k] < sizeof (m) / 4u) { out[n++] = (uint32_t)(op) << 24 | g->at[k]; } \
        ++k; } while (0)
    if (g->clut[0]) out[n++] = g->clut[0];
    if (g->clut[1]) out[n++] = g->clut[1];
    if (g->regs[0xc4]) out[n++] = g->regs[0xc4];
    for (uint32_t op = 0; op < 256u; ++op) if (kz_ge_plain(op) && g->regs[op]) out[n++] = g->regs[op];
    uint32_t k = 0;
    KZ_GE_MATRIX(g->world, 0x3a); KZ_GE_MATRIX(g->view, 0x3c); KZ_GE_MATRIX(g->proj, 0x3e); KZ_GE_MATRIX(g->tgen, 0x40); KZ_GE_MATRIX(g->bone, 0x2a);
#undef KZ_GE_MATRIX
    f->words += n;
}
/* As the PSP plugin reads the GE itself: 256 registers, then bones, world, view, projection and texture matrix. */
static inline void kz_ge_from(KzGe *g, KzFlat *f, const uint32_t *w) {
    memset(g, 0, sizeof *g);
    for (uint32_t op = 0; op < 256u; ++op) if (kz_ge_plain(op) || op == 0xc4u) g->regs[op] = op << 24 | (w[op] & 0xffffffu);
    g->clut[0] = g->regs[0xb0]; g->clut[1] = g->regs[0xb1];
    f->base = (w[0x10] & 0x0f0000u) << 8;
    const uint32_t *m = w + 256;
    for (uint32_t i = 0; i < 96u; ++i) g->bone[i] = *m++ & 0xffffffu;
    for (uint32_t i = 0; i < 12u; ++i) g->world[i] = *m++ & 0xffffffu;
    for (uint32_t i = 0; i < 12u; ++i) g->view[i] = *m++ & 0xffffffu;
    for (uint32_t i = 0; i < 16u; ++i) g->proj[i] = *m++ & 0xffffffu;
    for (uint32_t i = 0; i < 12u; ++i) g->tgen[i] = *m++ & 0xffffffu;
}

/* An address a list goes to: there and readable. */
static inline const uint8_t *kz_list_at(KzFlat *f, uint32_t at, uint32_t *bytes, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes) {
    if (f->keep) { const KzMoved *m; return (at & 3u) ? NULL : kz_keep_view(f->keep, ram, ram_base, ram_bytes, at, bytes, &m); }
    const uint8_t *const p = (const uint8_t *)kz_list_words(at, 1, ram, ram_base, ram_bytes);
    if (p && ram_bytes - (at - ram_base) < *bytes) *bytes = ram_bytes - (at - ram_base);
    return p;
}
static inline int kz_list_there(KzFlat *f, uint32_t at, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes) {
    uint32_t bytes = 4;
    return kz_list_at(f, at, &bytes, ram, ram_base, ram_bytes) != NULL;
}
/* The memory lists are in isn't cached. Some games (Daxter) call a few words thousands of times a
 * frame and come back: what was read around the call is still there then, and of what lies
 * behind a jump only a little is taken. For one walk: the game writes on between two. */
/* `guest`: the line's own address / KZ_LINE, where the GE reads it from its own place. 0: another, or not known. */
typedef struct { uintptr_t is[KZ_LINES_NEAR]; uint32_t guest[KZ_LINES_NEAR]; uint32_t words[KZ_LINES_NEAR][KZ_LINE / 4] __attribute__((aligned(8))); } KzLines;
/* `*count` words at `from`, or fewer; `ahead`: it goes on from the words before. */
static inline const uint32_t *kz_line(KzLines *l, const uint8_t *from, uint32_t *count, int ahead) {
    const uintptr_t first = (uintptr_t)from / KZ_LINE, last = ((uintptr_t)from + *count * 4u - 1u) / KZ_LINE;
    const uint32_t slot = (uint32_t)first % KZ_LINES_NEAR;
    uint32_t n = 0;
    do {
        const uintptr_t line = first + n;
        if (l->is[slot + n] != line) {
            if (n && !ahead) break;
            kz_fetch((uint8_t *)l->words[slot + n], (const uint8_t *)(line * KZ_LINE), KZ_LINE);
            l->is[slot + n] = line; l->guest[slot + n] = 0;
        }
        ++n;
    } while (first + n <= last && slot + n < KZ_LINES_NEAR);
    const uint32_t at = (uint32_t)((uintptr_t)from % KZ_LINE) / 4u, there = n * (KZ_LINE / 4u) - at;
    if (*count > there) *count = there;
    return l->words[slot] + at;
}
static inline void kz_flat_format(KzFlat *f, uint32_t vt) {
    if (vt != f->vtype || !f->size) { f->it = 0; f->size = kzodg_cpu_vtype_size(vt, &f->it); f->vtype = vt; }
}
/* A bounding box is not drawn, but its corners are read like a draw's: the next draw that
 * brings no address of its own goes on after them (Medal of Honor Heroes' levels). */
static inline void kz_flat_box(KzFlat *f, uint32_t cnt, const uint32_t *regs) {
    kz_flat_format(f, regs[0x12] & 0xffffffu);
    if (f->it) f->iaddr += cnt * (f->it == 1u ? 1u : 2u);
    else f->vaddr += cnt * f->size;
}
/* A draw of a running game: takes what won't stay, and says where its vertices are now. */
static inline uint32_t kz_flat_draw(KzFlat *f, uint32_t *out, uint32_t n, uint32_t word, const uint32_t *regs, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes) {
    const uint32_t vt = regs[0x12] & 0xffffffu, op = word >> 24, cnt = op == 4u ? word & 0xffffu : (word & 255u) * (word >> 8 & 255u);
    kz_flat_format(f, vt);
    if (f->watch && (regs[0x1e] & 1u)) kz_tex_watch(f->watch, regs, ram, ram_base, ram_bytes);
    const uint32_t it = f->it, wide = it == 1u ? 1u : 2u;
    uint32_t v = f->vaddr, i = f->iaddr, most = cnt;
    if (cnt && f->size) {
        if (it == 1u || it == 2u) {
            i = kz_keep_run(f->keep, i, cnt * wide, 0, ram, ram_base, ram_bytes);
            const KzOut kept = { .kept = f->keep->room, .kept_bytes = f->keep->bytes };
            uint32_t left = 0;
            const uint8_t *p = kz_there(&kept, ram, ram_bytes, ram_base, i, &left);
            most = 0;
            if (p && left >= cnt * wide && !(it == 2u && (i & 1u))) {
                p = kz_near_copy(f->keep->index, sizeof f->keep->index, p, cnt * wide);
                if (it == 1u) { for (uint32_t k = 0; k < cnt; ++k) if (p[k] >= most) most = p[k] + 1u; }
                else { const uint16_t *q = (const uint16_t *)(const void *)p; for (uint32_t k = 0; k < cnt; ++k) if (q[k] >= most) most = q[k] + 1u; }
            }
        }
        const uint32_t bytes = most * f->size;
        v = kz_keep_run(f->keep, v, bytes, (vt >> 7 & 3u) == 3u && !(vt >> 5 & 3u) && !(vt >> 9 & 3u) && bytes <= KZ_WORKED_OUT, ram, ram_base, ram_bytes);
    }
    if (v != f->told_v) {
        if (v >> 24 != f->told) { f->told = v >> 24; out[n++] = 0x10000000u | f->told << 16; }
        out[n++] = 0x01000000u | (v & 0xffffffu);
    }
    if (it && i != f->told_i) {
        if (i >> 24 != f->told) { f->told = i >> 24; out[n++] = 0x10000000u | f->told << 16; }
        out[n++] = 0x02000000u | (i & 0xffffffu);
    }
    f->told_v = v;
    if (it) { f->told_i = i + cnt * wide; f->iaddr += cnt * wide; }
    else { f->told_v = v + cnt * f->size; f->vaddr += cnt * f->size; }
    out[n++] = word;
    return n;
}

#define KZ_CALLED_BIT(a) (1u << (((a) >> 2 ^ (a) >> 7) & 31u))
/* Until the list stalls or ends. It can go on later, with another stall. */
static inline KzWalk kz_walk(KzList *l, KzFlat *f, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes, uint32_t most) {
    enum { KEEP = 0, SPECIAL = 1, MATRIX = 2, DRAW = 3, COPY = 4 };
    static const uint8_t kinds[256] = { [0x04] = DRAW, [0x05] = DRAW, [0x06] = DRAW, [0xea] = COPY, [0x01] = SPECIAL, [0x02] = SPECIAL, [0x07] = SPECIAL, [0x08] = SPECIAL, [0x09] = SPECIAL, [0x0a] = SPECIAL, [0x0b] = SPECIAL,
        [0x0c] = SPECIAL, [0x0e] = SPECIAL, [0x0f] = SPECIAL, [0x10] = SPECIAL, [0x13] = SPECIAL, [0x14] = SPECIAL,
        [0x2a] = MATRIX, [0x2b] = MATRIX, [0x3a] = MATRIX, [0x3b] = MATRIX, [0x3c] = MATRIX, [0x3d] = MATRIX, [0x3e] = MATRIX, [0x3f] = MATRIX, [0x40] = MATRIX, [0x41] = MATRIX, [0xc4] = MATRIX };
    static KzGe nobody;
    KzGe *const ge = f->ge ? f->ge : &nobody;
    uint32_t near[KZ_LOOK + 2] __attribute__((aligned(8)));
    KzLines lines;
    uint32_t ahead = ~0u;
    memset(lines.is, 0, sizeof lines.is); memset(lines.guest, 0, sizeof lines.guest);
    uint32_t called = 0; /* a bit for each place that may be in f->called */
    for (uint32_t k = 0; k < f->calleds; ++k) called |= KZ_CALLED_BIT(f->called[k].address);
    uint32_t *out = f->out, n = f->words;
    const uint32_t said = f->ge == NULL; /* every word, where no state was given before the list */
    if (l->paused) return KZ_PAUSED;
    if (f->keep) f->keep->waited = 1;
#define KZ_WALK_END(why) do { f->words = n; return (why); } while (0)
    for (uint32_t done = 0; done < most;) {
        if (l->pc == l->stall) KZ_WALK_END(KZ_STALLED);
        uint32_t count = KZ_LOOK;
        if (l->stall > l->pc && (l->stall - l->pc) / 4u < count) count = (l->stall - l->pc) / 4u;
        KZ_PHASE(KZ_AT_CAPTURE, 3);
        const uint32_t *w;
        const uint32_t line_of = l->pc / KZ_LINE, slot_of = line_of % KZ_LINES_NEAR, word_of = l->pc % KZ_LINE / 4u;
        if (lines.guest[slot_of] == line_of && line_of && count && !(l->pc & 3u)) { /* been here since the list began or a copy was made */
            if (count > KZ_LINE / 4u - word_of) count = KZ_LINE / 4u - word_of;
            if (n + 5u * count > f->room) KZ_WALK_END(KZ_NO_ROOM);
            w = lines.words[slot_of] + word_of;
        } else {
        uint32_t bytes = count * 4u;
        const uint8_t *from = count ? kz_list_at(f, l->pc, &bytes, ram, ram_base, ram_bytes) : NULL;
        if (!from && f->keep && l->depth && count) { /* the rest of a sublist is nowhere: go on after it */
            ++f->keep->lost;
            --l->depth;
            l->pc = l->from[l->depth].pc; l->offset = l->from[l->depth].offset; l->plain_depth = l->from[l->depth].plain_depth;
            if (l->from[l->depth].signal) f->base = l->from[l->depth].base;
            continue;
        }
        if (!from || bytes < 4u) KZ_WALK_END(KZ_BAD_ADDRESS);
        count = bytes / 4u;
        if (n + 5u * count > f->room) KZ_WALK_END(KZ_NO_ROOM); /* an address may need a BASE before it */
        const uint8_t *const line = (const uint8_t *)((uintptr_t)from & ~(uintptr_t)(KZ_LINE - 1));
        if ((uintptr_t)line >= (uintptr_t)ram && (uintptr_t)from - (uintptr_t)ram < ram_bytes && ram_bytes - (uint32_t)((uintptr_t)line - (uintptr_t)ram) >= KZ_LOOK * 4u + KZ_LINE) {
            w = kz_line(&lines, from, &count, l->pc == ahead);
            if (l->pc - ram_base == (uint32_t)((uintptr_t)from - (uintptr_t)ram) && (!f->keep || f->keep->high <= ram_base) && !((uintptr_t)ram % KZ_LINE))
                for (uint32_t k = 0, slot = (uint32_t)((uintptr_t)from / KZ_LINE % KZ_LINES_NEAR); k <= (word_of + count - 1u) / (KZ_LINE / 4u); ++k) lines.guest[slot + k] = line_of + k;
        } else w = (const uint32_t *)(const void *)kz_near_copy((uint8_t *)near, sizeof near, from, count * 4u);
        }
        ahead = l->pc + count * 4u;
        KZ_PHASE(KZ_AT_CAPTURE, 2);
        if (called & KZ_CALLED_BIT(l->pc)) for (uint32_t k = 0; k < f->calleds; ++k) if (f->called[k].address == l->pc) {
            w = memcpy(near, f->called[k].words, 12);
            if (count > 3u) count = 3u;
        }
        uint32_t next = l->pc + count * 4u;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t word = w[i], op = word >> 24;
            if (kinds[op] == KEEP) { /* what a register holds already needn't be said again: half of some games' lists */
                do {
                    const uint32_t held = ge->regs[op];
                    ge->regs[op] = out[n] = word;
                    n += (uint32_t)(held != word) | said;
                    if (++i == count) goto looked;
                    word = w[i]; op = word >> 24;
                } while (kinds[op] == KEEP);
            }
            if (kinds[op] == MATRIX) {
                out[n++] = word;
                if ((op & 1u) && op != 0xc4u) { /* a matrix comes in a row */
                    uint32_t *at, *const to = kz_ge_place(ge, op, &at), size = kz_ge_size(op), k = *at;
                    for (;;) {
                        if (k < size) to[k++] = word & 0xffffffu;
                        if (i + 1u == count || w[i + 1u] >> 24 != op) break;
                        out[n++] = word = w[++i];
                    }
                    *at = k;
                } else kz_ge_matrix(ge, op, word);
                continue;
            }
            const uint32_t val = word & 0xffffffu, pc = l->pc + i * 4u;
            if (kinds[op] == DRAW) {
                if (f->keep) {
                    KZ_PHASE(KZ_AT_CAPTURE, 9);
                    n = kz_flat_draw(f, out, n, word, ge->regs, ram, ram_base, ram_bytes);
                    KZ_PHASE(KZ_AT_CAPTURE, 2);
                } else ge->regs[op] = out[n++] = word;
                continue;
            }
            if (kinds[op] == COPY) {
                ge->regs[op] = out[n++] = word;
                if (!f->keep) continue;
                KZ_PHASE(KZ_AT_CAPTURE, 7);
                kz_keep_transfer(f->keep, ge->regs, word, ram, ram_base, ram_bytes);
                KZ_PHASE(KZ_AT_CAPTURE, 2);
                count = i + 1u; next = pc + 4u; /* what comes next may be what was copied */
                memset(lines.is, 0, sizeof lines.is); memset(lines.guest, 0, sizeof lines.guest);
                break;
            }
            uint32_t to = 0;
            switch (op) {
            case 0x01: case 0x02: {
                const uint32_t at = ((f->base | val) + l->offset) & 0x0fffffffu, high = at >> 24;
                if (f->keep) { if (op == 1u) f->vaddr = at; else f->iaddr = at; continue; } /* said with the draw */
                if (high != f->told) { out[n++] = 0x10000000u | high << 16; f->told = high; }
                out[n++] = op << 24 | (at & 0xffffffu);
                continue;
            }
            case 0x07: if (f->keep) kz_flat_box(f, val & 0xffffu, ge->regs); continue;
            case 0x10: f->base = (val & 0x0f0000u) << 8; continue;
            case 0x13: l->offset = val << 8; continue;
            case 0x14: l->offset = pc; continue;
            case 0x08: to = ((f->base | (val & 0xfffffcu)) + l->offset) & 0x0fffffffu; next = to;
                if (f->keep && l->depth <= 1u) kz_keep_jump(f->keep, pc, to);
                break;
            case 0x0a:
                to = ((f->base | (val & 0xfffffcu)) + l->offset) & 0x0fffffffu;
                if (l->plain_depth >= 2u || l->depth == KZ_CALLS || !((to >= KZ_LINE && lines.guest[to / KZ_LINE % KZ_LINES_NEAR] == to / KZ_LINE) || kz_list_there(f, to, ram, ram_base, ram_bytes))) continue;
                l->from[l->depth].pc = pc + 4u; l->from[l->depth].offset = l->offset; l->from[l->depth].plain_depth = l->plain_depth; l->from[l->depth].signal = 0;
                ++l->depth; ++l->plain_depth;
                next = to;
                break;
            case 0x0b:
            back:
                if (!l->depth) continue;
                --l->depth;
                next = l->from[l->depth].pc; l->offset = l->from[l->depth].offset; l->plain_depth = l->from[l->depth].plain_depth;
                if (l->from[l->depth].signal) f->base = l->from[l->depth].base;
                break;
            case 0x0c: {
                uint32_t one = 4, before = i ? w[i - 1u] : 0u;
                const uint8_t *p = i ? NULL : kz_list_at(f, pc - 4u, &one, ram, ram_base, ram_bytes);
                if (p) memcpy(&before, p, 4);
                if (before >> 24 == 0x0fu) {
                    l->pc = pc + 4u;
                    if (l->pausing) { l->pausing = 0; l->paused = 1; KZ_WALK_END(KZ_PAUSED); }
                    KZ_WALK_END(KZ_FINISHED);
                }
                if (before >> 24 != 0x0eu) continue;
                const uint32_t what = before >> 16 & 255u, target = ((before & 0xffffu) << 16 | (val & 0xffffu)) & ~3u;
                if (what == 0x03u) { l->pausing = 1; continue; }
                if (what == 0x12u) goto back;
                if (what < 0x10u || what > 0x16u) continue;
                to = (what <= 0x11u ? target : what <= 0x14u ? pc - 4u + target : ((f->base | target) + l->offset)) & 0x0fffffffu;
                if (!kz_list_there(f, to, ram, ram_base, ram_bytes)) continue;
                if (what == 0x11u || what == 0x14u || what == 0x16u) {
                    if (l->depth == KZ_CALLS) continue;
                    l->from[l->depth].pc = pc + 4u; l->from[l->depth].offset = l->offset; l->from[l->depth].plain_depth = l->plain_depth;
                    l->from[l->depth].base = f->base; l->from[l->depth].signal = 1;
                    ++l->depth; l->plain_depth = 0;
                }
                next = to;
                break;
            }
            default: continue; /* the jump past what a bounding box hides (we draw it), SIGNAL and FINISH: END looks at them */
            }
            count = i + 1u; /* went somewhere else */
        }
    looked:
        done += count;
        l->pc = next;
    }
#undef KZ_WALK_END
    f->words = n;
    return KZ_TOO_LONG;
}
#endif
