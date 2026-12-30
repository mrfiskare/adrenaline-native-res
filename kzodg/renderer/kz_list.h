/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Follows a running game's display lists and writes what the GE executes as one flat
 * list, the kind kz_group() reads: no jumps, calls or origins are left, and vertex and
 * index addresses are whole ones (OFFSET is 0, BASE holds only their upper bits).
 * The rules are those of the reference renderer (core/src/display_list.rs). */
#ifndef KZODG_LIST_H
#define KZODG_LIST_H

#include "kz_group.h"

enum { KZ_CALLS = 32, KZ_LOOK = 64 /* words read at once */ };
typedef enum { KZ_STALLED = 0, KZ_FINISHED, KZ_PAUSED, KZ_BAD_ADDRESS, KZ_NO_ROOM, KZ_TOO_LONG } KzWalk;

typedef struct {
    uint32_t pc, stall;          /* stall 0: none */
    uint32_t offset;
    uint32_t depth, plain_depth; /* plain_depth: calls since the last signal call; the GE nests only two */
    struct { uint32_t pc, offset, base, plain_depth; uint8_t signal; } from[KZ_CALLS];
    uint8_t pausing, paused;
} KzList;

typedef struct {                 /* belongs to the GE, not to one list */
    uint32_t base;
    uint32_t told;               /* the BASE that is in the flat list; ~0: none */
    uint32_t *out, words, room;
} KzFlat;

static inline void kz_list_start(KzList *l, uint32_t address, uint32_t stall) {
    memset(l, 0, sizeof *l);
    l->pc = address & 0x0fffffffu; l->stall = stall & 0x0fffffffu;
}
/* A new flat list. The GE's BASE goes on. */
static inline void kz_flat_start(KzFlat *f, uint32_t *out, uint32_t room) {
    f->out = out; f->room = room; f->words = 0; f->told = ~0u;
    if (room) out[f->words++] = 0x13000000u;
}

static inline const uint32_t *kz_list_words(uint32_t at, uint32_t n, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes) {
    const uint32_t off = at - ram_base;
    return at < ram_base || (at & 3u) || off > ram_bytes || n * 4u > ram_bytes - off ? NULL : (const uint32_t *)(const void *)(ram + off);
}

/* Until the list stalls or ends. It can go on later, with another stall. */
static inline KzWalk kz_walk(KzList *l, KzFlat *f, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes, uint32_t most) {
    enum { KEEP = 0, SPECIAL = 1 };
    static const uint8_t kinds[256] = { [0x01] = SPECIAL, [0x02] = SPECIAL, [0x07] = SPECIAL, [0x08] = SPECIAL, [0x09] = SPECIAL, [0x0a] = SPECIAL, [0x0b] = SPECIAL,
        [0x0c] = SPECIAL, [0x0e] = SPECIAL, [0x0f] = SPECIAL, [0x10] = SPECIAL, [0x13] = SPECIAL, [0x14] = SPECIAL };
    uint32_t near[KZ_LOOK + 2] __attribute__((aligned(8)));
    uint32_t *out = f->out, n = f->words;
    if (l->paused) return KZ_PAUSED;
#define KZ_WALK_END(why) do { f->words = n; return (why); } while (0)
    for (uint32_t done = 0; done < most;) {
        if (l->pc == l->stall) KZ_WALK_END(KZ_STALLED);
        uint32_t count = KZ_LOOK;
        if (l->stall > l->pc && (l->stall - l->pc) / 4u < count) count = (l->stall - l->pc) / 4u;
        const uint32_t *from = kz_list_words(l->pc, 1, ram, ram_base, ram_bytes);
        if (!from || !count) KZ_WALK_END(KZ_BAD_ADDRESS);
        const uint32_t left = (ram_bytes - (l->pc - ram_base)) / 4u;
        if (left < count) count = left;
        if (n + 2u * count > f->room) KZ_WALK_END(KZ_NO_ROOM); /* an address may need a BASE before it */
        const uint32_t *w = (const uint32_t *)(const void *)kz_near_copy((uint8_t *)near, sizeof near, (const uint8_t *)from, count * 4u);
        uint32_t next = l->pc + count * 4u;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t word = w[i], op = word >> 24, val = word & 0xffffffu, pc = l->pc + i * 4u;
            if (kinds[op] == KEEP) { out[n++] = word; continue; }
            uint32_t to = 0;
            switch (op) {
            case 0x01: case 0x02: {
                const uint32_t at = ((f->base | val) + l->offset) & 0x0fffffffu, high = at >> 24;
                if (high != f->told) { out[n++] = 0x10000000u | high << 16; f->told = high; }
                out[n++] = op << 24 | (at & 0xffffffu);
                continue;
            }
            case 0x10: f->base = (val & 0x0f0000u) << 8; continue;
            case 0x13: l->offset = val << 8; continue;
            case 0x14: l->offset = pc; continue;
            case 0x08: to = ((f->base | (val & 0xfffffcu)) + l->offset) & 0x0fffffffu; next = to; break;
            case 0x0a:
                to = ((f->base | (val & 0xfffffcu)) + l->offset) & 0x0fffffffu;
                if (l->plain_depth >= 2u || l->depth == KZ_CALLS || !kz_list_words(to, 1, ram, ram_base, ram_bytes)) continue;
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
                const uint32_t *p = kz_list_words(pc - 4u, 1, ram, ram_base, ram_bytes);
                const uint32_t before = i ? w[i - 1u] : p ? *p : 0u;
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
                if (!kz_list_words(to, 1, ram, ram_base, ram_bytes)) continue;
                if (what == 0x11u || what == 0x14u || what == 0x16u) {
                    if (l->depth == KZ_CALLS) continue;
                    l->from[l->depth].pc = pc + 4u; l->from[l->depth].offset = l->offset; l->from[l->depth].plain_depth = l->plain_depth;
                    l->from[l->depth].base = f->base; l->from[l->depth].signal = 1;
                    ++l->depth; l->plain_depth = 0;
                }
                next = to;
                break;
            }
            default: continue; /* a bounding box, the jump past what it hides (we draw it), SIGNAL and FINISH: END looks at them */
            }
            count = i + 1u; /* went somewhere else */
        }
        done += count;
        l->pc = next;
    }
#undef KZ_WALK_END
    f->words = n;
    return KZ_TOO_LONG;
}
#endif
