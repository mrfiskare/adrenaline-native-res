/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a running game's memory needs beyond a recording's. A game goes on while its last
 * frame is drawn, so what it writes anew each frame has to be taken while it still waits:
 * vertices in the list's own memory, those its CPU works out, and any that were different
 * the last time. All others stay where they are (the rules of core/src/raw_arena.rs).
 * And it may have lists and vertices copied into video memory and use them there: they are
 * read where they were copied from (core/src/ge_writes.rs), in the order of the list. */
#ifndef KZODG_KEEP_H
#define KZODG_KEEP_H

#include "kz_group.h"

enum { KZ_MOVES = 384, KZ_SEEN = 16384 /* 2048 times 8 */, KZ_LIST_DATA = 256 * 1024, KZ_WORKED_OUT = 64 * 1024, KZ_UNLOOKED = 1024, KZ_CHECKED = 768, KZ_RESTLESS = 200,
    KZ_RESERVED = 128 * 1024 /* of the room for copies: only for what is worked out anew */ };
enum { KZ_CHANGED = 0, KZ_SAME = 1, KZ_NEW = 2 };

typedef struct { uint32_t start, end, source, sample; uint8_t steady, old; } KzMoved; /* source 0: not known; sample: of the source, as it was copied; old, KZ_OLD: copied in an earlier frame, and its source not looked at in this one, KZ_THERE: only video memory has it */
enum { KZ_OLD = 1, KZ_THERE = 2 };

typedef struct {
    KzMoved moved[KZ_MOVES]; uint32_t moves, low, high; /* this frame's copies, oldest first, and where all of them lie */
    struct { uint32_t what, sample; } seen[KZ_SEEN];
    /* Runs left in their place whose memory is looked at again when the frame is over, one of
     * eight each frame. A game that waits for the GE may use the same memory for several draws
     * of a frame: each time they are met they read as before, and still they don't stay. Such
     * a run is copied the next KZ_RESTLESS times. */
    struct { uint32_t a, bytes, at, sample; } checked[KZ_CHECKED]; uint32_t checks, looks, frames, rewritten;
    uint8_t restless[KZ_SEEN], last[KZ_SEEN]; /* last: the frame it was asked about, its low byte */
    uint32_t data_start, data_end;  /* what the frame's list jumps over */
    uint8_t *room; uint32_t bytes, used; /* the copies of this frame */
    uint32_t from, end, to;         /* the last copy: guest addresses, and its place */
    int waited;                     /* the list has stalled since, or another began: the game may have written there */
    const uint8_t *vram; int (*vram_ready)(uint32_t address); /* video memory as it was, and whether a KiB of it is there (asks for it if not) */
    uint32_t copied, full, lost, sources; /* since the frame began: bytes, runs without room, reads of nothing, runs drawn from a copy's source */
    uint32_t why[10];               /* of `copied`, by reason: in the list's own memory, worked out though it read as before, worked out and other, new or not as before,
                                     * out of a copy whose source is, in video memory and nobody knows from where. Then the frame's copies of the GE's: all,
                                     * those whose source was never seen, those whose source was another, and one of those sources */
    uint32_t sampled;               /* what kz_keep_look() saw last */
    uint32_t plain_free;            /* up to where a run after `plain_end` needs no other question */
    uint32_t plain_end, unlooked;   /* where the last run that stays in its place ended, and how much went by since one was looked at */
    uint32_t row_end;               /* the same, but a stall in between doesn't matter */
    uint32_t near, near_end, near_source; /* places the last copy that supplied a run is the newest for, and where `near` came from */
    uint8_t index[16384 + 8] __attribute__((aligned(8)));
} KzKeep;

static inline void kz_keep_frame(KzKeep *k, uint8_t *room, uint32_t bytes) {
    /* What was copied into video memory is still there in the next frame, and a game may not copy it again
     * (Daxter's menu, now and then): then it is still read where it came from. */
    uint32_t kept = 0;
    k->low = ~0u; k->high = 0;
    for (uint32_t i = k->moves > KZ_MOVES * 3u / 4u ? k->moves - KZ_MOVES * 3u / 4u : 0u; i < k->moves; ++i) {
        KzMoved m = k->moved[i];
        if (m.start < 0x04000000u || m.end > 0x04200000u) continue;
        if (m.old != KZ_THERE) m.old = m.source ? KZ_OLD : KZ_THERE;
        k->moved[kept++] = m;
        if (m.start < k->low) k->low = m.start;
        if (m.end > k->high) k->high = m.end;
    }
    k->moves = kept;
    k->room = room; k->bytes = bytes; k->used = 0;
    k->from = k->end = k->to = k->plain_end = k->row_end = k->near_end = 0;
    k->copied = k->full = k->lost = k->sources = 0;
    memset(k->why, 0, sizeof k->why);
    k->checks = k->looks = 0; ++k->frames;
}
static inline uint32_t kz_keep_place(uint32_t a) { return a >= 0x04000000u && a < 0x04800000u ? 0x04000000u | (a & 0x1fffffu) : a; }

static inline uint32_t kz_keep_sample(const uint8_t *p, uint32_t bytes, uint32_t looks);
/* Where the GE finds the bytes at `a`: a pointer, and in `*len` how many of the wanted ones
 * go on there. NULL: not known. `*moved`: the copy that supplies them, or NULL. */
static inline const uint8_t *kz_keep_view(KzKeep *k, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes, uint32_t a, uint32_t *len, const KzMoved **moved) {
    a = kz_keep_place(a);
    *moved = NULL;
    if (a < k->high && *len && a + *len > k->low) {
        for (uint32_t i = k->moves; i--; ) {
            KzMoved *const m = &k->moved[i];
            if (a >= m->start && a < m->end) {
                if (m->end - a < *len) *len = m->end - a;
                if (m->old == KZ_OLD) {
                    m->steady = kz_keep_sample(ram + (m->source - ram_base), m->end - m->start, 8u) == m->sample;
                    m->old = m->steady ? 0 : KZ_THERE;
                }
                if (m->old) break;
                *moved = m;
                if (!m->source) return NULL;
                a = m->source + (a - m->start);
                break;
            }
            if (m->start > a && m->start - a < *len) *len = m->start - a; /* a newer copy begins there */
        }
    }
    if (a >= ram_base && a - ram_base < ram_bytes) {
        const uint32_t left = ram_bytes - (a - ram_base);
        if (left < *len) *len = left;
        return ram + (a - ram_base);
    }
    if (a >= 0x04000000u && a < 0x04200000u && k->vram) {
        const uint32_t left = 1024u - (a & 1023u);
        if (left < *len) *len = left;
        return k->vram_ready && !k->vram_ready(a) ? NULL : k->vram + (a - 0x04000000u);
    }
    return NULL;
}

static inline uint32_t kz_keep_sample(const uint8_t *p, uint32_t bytes, uint32_t looks) {
    uint32_t sample = bytes;
    const uint8_t *const q = p + (-(uintptr_t)p & 3u);
    const uint32_t lead = (uint32_t)(q - p), words = bytes > lead ? (bytes - lead) / 4u : 0u;
    if (words) for (uint32_t i = 0; i < looks; ++i) sample = (sample ^ *(const uint32_t *)(const void *)(q + (words - 1u) * i / (looks - 1u) * 4u)) * 0x01000193u;
    return sample;
}
/* Whether a place read the same the last time it was asked about, if it was; notes what it reads now. */
static inline int kz_keep_look(KzKeep *k, uint32_t a, const uint8_t *p, uint32_t bytes, uint32_t looks) {
    KZ_PHASE(KZ_AT_CAPTURE, 5);
    const uint32_t sample = kz_keep_sample(p, bytes, looks);
    KZ_PHASE(KZ_AT_CAPTURE, 9);
    const uint32_t what = a ^ bytes * 0x85ebca6bu; /* one draw may take more of the same vertices than another */
    /* Eight places to choose from: draws that share one would push each other out in every frame. */
    const uint32_t mixed = (what ^ what >> 15) * 0x9e3779b1u, set = (((mixed ^ mixed >> 13) * 0xc2b2ae35u) >> 21) * 8u;
    uint32_t at = set;
    while (at < set + 8u && k->seen[at].what != what) ++at;
    int same = at == set + 8u ? KZ_NEW : k->seen[at].sample == sample ? KZ_SAME : KZ_CHANGED;
    if (at == set + 8u) {
        for (at = set; at < set + 8u && k->seen[at].what; ) ++at;
        if (at == set + 8u) { /* the one nobody asked about for longest */
            at = set;
            for (uint32_t i = set + 1u; i < set + 8u; ++i) if ((uint8_t)(k->frames - k->last[i]) > (uint8_t)(k->frames - k->last[at])) at = i;
        }
        k->seen[at].what = what; k->restless[at] = 0;
    }
    k->seen[at].sample = k->sampled = sample; k->last[at] = (uint8_t)k->frames;
    if (k->restless[at]) { --k->restless[at]; same = KZ_CHANGED; }
    if (same && looks == 3u && (same == KZ_NEW || ((k->looks++ ^ k->frames) & 7u) == 0u) && k->checks < KZ_CHECKED) {
        k->checked[k->checks].a = a; k->checked[k->checks].bytes = bytes; k->checked[k->checks].at = at; k->checked[k->checks++].sample = sample;
    }
    return same;
}
/* Is the last copy still what stands there? A game that waits for the GE writes the next
 * draw's vertices where the last one's were. */
static inline void kz_keep_again(KzKeep *k, const uint8_t *ram, uint32_t ram_base) {
    k->waited = 0;
    if (!k->end || k->from < ram_base) return;
    const uint32_t bytes = k->end - k->from, looks = bytes >= 256u ? 16u : 8u;
    KZ_PHASE(KZ_AT_CAPTURE, 4);
    if (kz_keep_sample(ram + (k->from - ram_base), bytes, looks) != kz_keep_sample(k->room + k->to, bytes, looks)) { k->end = 0; ++k->rewritten; }
    KZ_PHASE(KZ_AT_CAPTURE, 9);
}
/* The frame is whole: does what was left in its place still stand there? */
static inline void kz_keep_over(KzKeep *k, const uint8_t *ram, uint32_t ram_base) {
    for (uint32_t i = 0; i < k->checks; ++i) {
        if (k->checked[i].a < ram_base) continue;
        if (kz_keep_sample(ram + (k->checked[i].a - ram_base), k->checked[i].bytes, 3u) == k->checked[i].sample) continue;
        k->restless[k->checked[i].at] = KZ_RESTLESS; ++k->rewritten;
    }
    k->checks = 0;
}

/* The GE copies a rectangle: `r` are its registers. */
static inline void kz_keep_transfer(KzKeep *k, const uint32_t *r, uint32_t word, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes) {
    const uint32_t bytes = word & 1u ? 4u : 2u, from_pitch = (r[0xb3] & 0x7ffu) * bytes, to_pitch = (r[0xb5] & 0x7ffu) * bytes;
    const uint32_t row = ((r[0xee] & 0x3ffu) + 1u) * bytes, rows = (r[0xee] >> 10 & 0x3ffu) + 1u;
    const uint32_t from = kz_keep_place((((r[0xb2] & 0xfffff0u) | (r[0xb3] & 0xff0000u) << 8) + (r[0xeb] >> 10 & 0x3ffu) * from_pitch + (r[0xeb] & 0x3ffu) * bytes) & 0x0fffffffu);
    const uint32_t to = kz_keep_place((((r[0xb4] & 0xfffff0u) | (r[0xb5] & 0xff0000u) << 8) + (r[0xec] >> 10 & 0x3ffu) * to_pitch + (r[0xec] & 0x3ffu) * bytes) & 0x0fffffffu);
    const int whole = rows == 1u || (from_pitch == row && to_pitch == row);
    const uint32_t size = whole ? row * rows : to_pitch * (rows - 1u) + row, end = to + size;
    KzMoved n = { to, end, 0, 0, 0, 0 };
    ++k->why[6];
    k->end = k->plain_end = k->near_end = 0; /* what was copied for a draw may be something else now */
    if (whole) {
        uint32_t len = size;
        const KzMoved *m;
        const uint8_t *p = from >= ram_base ? kz_keep_view(k, ram, ram_base, ram_bytes, from, &len, &m) : NULL;
        if (p && len == size && !m && (from >= end || from + size <= to)) {
            const int met = kz_keep_look(k, from, p, size, 8u);
            n.source = from; n.steady = met == KZ_SAME; n.sample = k->sampled;
            k->why[7] += met == KZ_NEW; k->why[8] += met == KZ_CHANGED;
            if (met != KZ_SAME) k->why[9] = from;
        }
    }
    uint32_t kept = k->moves;
    if (to < k->high && end > k->low) { /* else it covers none of them: most follow one another */
        kept = 0;
        for (uint32_t i = 0; i < k->moves; ++i) if (k->moved[i].start < to || k->moved[i].end > end) { if (kept != i) k->moved[kept] = k->moved[i]; ++kept; }
    }
    if (kept == KZ_MOVES) { if (!k->moved[0].old) ++k->lost; memmove(k->moved, k->moved + 1, (KZ_MOVES - 1u) * sizeof k->moved[0]); --kept; }
    k->moved[kept] = n; k->moves = kept + 1u;
    if (to < k->low) k->low = to;
    if (end > k->high) k->high = end;
}

static inline void kz_keep_jump(KzKeep *k, uint32_t from, uint32_t to) {
    if (to <= from || to - from > KZ_LIST_DATA) return;
    if (!k->data_end || from < k->data_end || from - k->data_end > KZ_LIST_DATA) k->data_start = from;
    k->data_end = to; k->plain_end = 0;
}

/* Copies `bytes` at `a` and gives their place; 0: no room, `reserved` bytes left alone, or they are nowhere. */
static inline uint32_t kz_keep_copy(KzKeep *k, uint32_t a, uint32_t bytes, uint32_t reserved, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes) {
    const uint32_t end = a + bytes;
    uint32_t to, at;
    if (k->end && a >= k->from && a <= k->end + 64u && k->to + (end - k->from) <= k->bytes) { /* goes on after the last one: neighbours stay neighbours */
        to = k->to + (a - k->from); at = k->end;
        if (end <= at) return KZ_OWN_BASE + to;
        if (reserved && to + bytes > k->bytes - reserved) { ++k->full; return 0; }
    } else {
        to = ((k->used + 15u) & ~15u) + (a & 15u); at = a;
        if (!k->used) to += 16u; /* a copy may read a little before its place */
        if (to > k->bytes || bytes > k->bytes - to || k->bytes - to - bytes < reserved) { ++k->full; return 0; }
        k->from = a; k->to = to;
    }
    KZ_PHASE(KZ_AT_CAPTURE, 6);
    while (at < end) {
        uint32_t len = end - at;
        const KzMoved *m;
        const uint8_t *p = kz_keep_view(k, ram, ram_base, ram_bytes, at, &len, &m);
        if (!p) { ++k->lost; k->end = 0; return 0; }
        uint8_t *const q = k->room + k->to + (at - k->from);
        const uint32_t lead = (uint32_t)((uintptr_t)q & 7u);
        /* `q` and `p` lie the same way in 8 bytes: whole bursts, with a little of what is before. */
        if (((uintptr_t)p & 7u) == lead && at == k->from) kz_fetch(q - lead, p - lead, len + lead);
        else memcpy(q, p, len);
        k->copied += len;
        at += len;
    }
    KZ_PHASE(KZ_AT_CAPTURE, 9);
    k->end = end;
    k->used = k->to + (end - k->from);
    return KZ_OWN_BASE + to;
}

/* Where a draw's bytes are best read: their own place, a copy's source or a copy of ours. */
static inline uint32_t kz_keep_run(KzKeep *k, uint32_t a, uint32_t bytes, int worked_out, const uint8_t *ram, uint32_t ram_base, uint32_t ram_bytes) {
    const uint32_t place = kz_keep_place(a);
    uint32_t len = bytes;
    const KzMoved *m;
    if (!bytes) return a;
    /* Nearly all: a strip right after one that stays in its place. */
    if (k->plain_end && place - k->plain_end <= 64u && k->unlooked + bytes <= KZ_UNLOOKED && place + bytes <= k->plain_free && !worked_out && !k->waited) {
        k->unlooked += bytes; k->plain_end = k->row_end = place + bytes;
        return place;
    }
    if (k->waited) { kz_keep_again(k, ram, ram_base); k->plain_end = 0; }
    if (k->end && place >= k->from && place + bytes <= k->end) return KZ_OWN_BASE + k->to + (place - k->from);
    /* Models a game has copied into video memory: thousands of strips out of a few copies, in a list of hundreds. */
    if (place >= k->near && place + bytes <= k->near_end) { ++k->sources; return k->near_source + (place - k->near); }
    const uint8_t *p = kz_keep_view(k, ram, ram_base, ram_bytes, place, &len, &m);
    if (p && len == bytes) {
        if (m && m->steady) {
            uint32_t from = m->start, end = m->end;
            for (const KzMoved *n = k->moved + k->moves; --n > m; ) { /* `m` is the newest at `place`, and newer ones lie around it */
                if (n->end <= place) { if (n->end > from) from = n->end; }
                else if (n->start < end) end = n->start;
            }
            ++k->sources;
            k->near = from; k->near_end = end; k->near_source = m->source + (from - m->start);
            return m->source + (place - m->start);
        }
        if (!m && place >= ram_base && !worked_out && !(place < k->data_end && place + bytes > k->data_start)) {
            /* Models come as thousands of short strips, one behind the other in memory, some with a few words between. What a game
             * changes it changes as a whole: of such a row one strip in KZ_UNLOOKED bytes is looked
             * at. Each look waits for memory that isn't cached. */
            const int goes_on = k->plain_end && place - k->plain_end <= 64u && k->unlooked + bytes <= KZ_UNLOOKED;
            /* Which of a row are looked at changes with every stall. One never looked at that goes on
             * after one that stays is no news: else a whole row of them would be copied. */
            const int met = goes_on ? KZ_SAME : kz_keep_look(k, place, p, bytes, 3u);
            if (met == KZ_SAME || (met == KZ_NEW && k->row_end && place - k->row_end <= 64u)) {
                k->unlooked = goes_on ? k->unlooked + bytes : 0u; k->plain_end = k->row_end = place + bytes;
                uint32_t free = ram_base + ram_bytes;
                if (place < k->high) free = place < k->low ? k->low : place;
                if (place < k->data_end && k->data_start < free) free = k->data_start; /* behind `place` or not: then every run asks */
                if (place < k->end && k->from < free) free = k->from;
                k->plain_free = free;
                return place;
            }
        }
    }
    k->plain_end = k->row_end = 0;
    /* What is worked out anew each time comes first: games write others there soon, and draw it last
     * (Daxter's black layer behind its save list). The rest leaves room for it. */
    const int listed = place < k->data_end && place + bytes > k->data_start, must = listed || worked_out;
    const uint32_t before = k->copied;
    const uint32_t copy = kz_keep_copy(k, place, bytes, must ? 0u : KZ_RESERVED, ram, ram_base, ram_bytes);
#ifdef KZ_PHASES
    if (k->copied != before && p && len == bytes)
        k->why[listed ? 0 : m ? 4 : place < ram_base ? 5 : !worked_out ? 3 : kz_keep_look(k, place, p, bytes, 3u) == KZ_SAME ? 1 : 2] += k->copied - before;
#else
    (void)before;
#endif
    if (copy) return copy;
    return p && len == bytes && m ? m->source + (place - m->start) : a;
}
#endif
