/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kz_live.h"
#include "kz_cull.h"
#include "kz_list.h"
#include "kz_render.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

enum { CANVAS = KZ_CANVAS_W * KZ_CANVAS_H * 4, CANVAS_DEPTH = KZ_CANVAS_W * 288 * 4, GROUPS = 4096, POOL = 400 * 1024, GATHER = 1024 * 1024 + 4096, INDICES = 448 * 1024, CORNERS = 512 * 1024, UNIFORMS = 768 * 1024, TRANSFERS = 2048,
       LIST = 160 * 1024 /* words */, TEXELS = 10 * 1024 * 1024 - KZ_CANVASES * CANVAS - CANVAS_DEPTH - 256 * 1024 /* the plans */ - 1792 * 1024 /* larger pools and uniforms */, COLOR = KZ_PITCH * KZ_H * 4, STAGE = 1536 * 1024,
       LISTS = 3, SLOTS = 4, KEPT = 512 * 1024, WATCH = 4096 /* of it */, PAUSE = 100 * 1000 /* us */, AFTER = 6 /* pictures */, CONTEXTS = 8, QUEUE = 32, CALLED = 16, BEHIND = 2 /* pictures the GPU may still have to do */, MOST = 400000, BATCH = 48 /* groups */ };

typedef struct { uint32_t *words; uint8_t *kept; uint32_t count, target, number, bad, us, at, gap, began; } Flat; /* `kept` goes on with the frame into its slot, whose old one comes back */
typedef struct {
    KzGroup *groups; KzClears *clears; uint32_t *pool; KzTransfer *transfers; uint16_t *index; uint8_t *corner, *kept;
    KzOut out; KzStats stats; KzCull cull;
    uint32_t number, at, issued;      /* the last picture drawn with it */
    uint8_t ours, fill;
    uint32_t target; /* the PSP's buffer it is for */
    uint32_t gap, began; /* ms: it came after a pause, KZ_WATCHED; us: when its list came */
    KzPlan plan;
} Slot;
#define FRESH 0x100u              /* in a mailbox: nobody has taken it yet */

static struct {
    KzLiveMemory m;
    /* "list" */
    KzGe ge; KzFlat flat;
    struct { KzList l; int32_t id; } queue[QUEUE];
    uint32_t flipped, watching, gap, began;
    uint32_t queued, walking, number, us_walk, list_bad, walked;
    KzKeep *keep;
    struct { uint32_t address, base, vaddr, iaddr; KzGe ge; } saved[CONTEXTS]; uint32_t saveds, next_saved;
    KzCalled called[CALLED]; uint32_t calleds;
    Flat lists[LISTS];
    uint32_t flat_box;            /* list -> group: the newest whole frame, or an old buffer */
    /* group and cull */
    KzWork work; KzMeshes *boxes; KzUploads uploads;
    uint16_t *scratch; uint8_t *corners;
    uint32_t grouping_list, grouping_slot, done;
    Slot slot[SLOTS]; Slot *looking;
    uint32_t slot_box;            /* group -> draw */
    uint32_t loaded;              /* pictures in a row left out because their textures had changed */
    uint32_t late;                /* the last picture took too long and wasn't shown */
    uint32_t vram_used[64];
    uint8_t *uniforms;            /* for two pictures in turn */
    SceUID given, look, looked, gave;
    volatile uint32_t gave_at, gave_picture, peek, peek_from, peek_last; uint32_t scene_value; KzCounts peek_counts;
    /* "draw" */
    uint32_t spare[2];            /* slots drawn last, the older one first */
    SceGxmRenderTarget *rt; SceGxmColorSurface surface[3]; SceGxmDepthStencilSurface ds; KzCanvases canvases;
    uint8_t *color[3], *depth, *canvas, *texels, *stage, *gather;
    uint32_t texel_bytes;
    uint32_t held_number[2], last_pool; /* the number of that picture, and how long the last list was */
    struct { uint32_t target, number; } lost[3][2]; uint32_t lose[3]; /* frames never drawn, the newest two by each of three threads */
    uint32_t holds[2]; /* whose picture color[0] and [1] have, ~0: nobody's */
    uint32_t pictures, shown, opened, others, crowded; /* crowded: pictures in a row whose textures had no room; others: frames in a row that were not for us */
    KzLiveNumbers n;
} S;

static uint32_t now(void) { return (uint32_t)sceKernelGetProcessTimeWide(); }
#ifndef KZ_LIVE_LIBC
/* The plugin has no C library: this is all kz_render.c asks of one, once. */
void *memalign(size_t align, size_t bytes);
void free(void *p);
void *memalign(size_t align, size_t bytes) { (void)align; return bytes <= STAGE ? S.stage : NULL; }
void free(void *p) { (void)p; }
#endif

void kz_live_bytes(uint32_t *surfaces, uint32_t *slots, uint32_t *cached) {
    *surfaces = 4u * COLOR + KZ_CANVASES * CANVAS + CANVAS_DEPTH + TEXELS;
    *slots = SLOTS * (INDICES * 2u + CORNERS) + 2u * UNIFORMS + (LISTS + SLOTS) * KEPT;
    *cached = LISTS * LIST * 4u + SLOTS * (GROUPS * sizeof(KzGroup) + sizeof(KzClears) + POOL * 4u + TRANSFERS * sizeof(KzTransfer)) + INDICES * 2u + CORNERS + STAGE + GATHER + ((sizeof(KzKeep) + 63u) & ~63u) + ((sizeof(KzMeshes) + 63u) & ~63u) + 1024u;
}

/* ---- "list" ---- */

static void next_flat(void) {
    Flat *f = &S.lists[S.walking];
    kz_flat_start(&S.flat, f->words, LIST);
    kz_keep_frame(S.keep, f->kept, KEPT - WATCH);
    S.flat.watch = NULL; S.gap = S.began = 0;
    S.flat.keep = S.keep; S.flat.ge = &S.ge; S.flat.called = S.called;
    kz_ge_words(&S.ge, &S.flat);
    S.walked = S.us_walk = S.list_bad = 0;
}
static void save(uint32_t context) {
    context &= 0x0fffffffu;
    uint32_t i = 0;
    while (i < S.saveds && S.saved[i].address != context) ++i;
    if (i == S.saveds) { if (i < CONTEXTS) ++S.saveds; else { i = S.next_saved; S.next_saved = (i + 1u) % CONTEXTS; } }
    S.saved[i].address = context; S.saved[i].base = S.flat.base; S.saved[i].vaddr = S.flat.vaddr; S.saved[i].iaddr = S.flat.iaddr; S.saved[i].ge = S.ge;
    ++S.n.saves;
}
static void restore(uint32_t context) {
    context &= 0x0fffffffu;
    for (uint32_t i = 0; i < S.saveds; ++i) if (S.saved[i].address == context) {
        S.ge = S.saved[i].ge; S.flat.base = S.saved[i].base; S.flat.vaddr = S.saved[i].vaddr; S.flat.iaddr = S.saved[i].iaddr;
        if (S.flat.words + KZ_GE_WORDS > S.flat.room) S.list_bad = 1;
        kz_ge_words(&S.ge, &S.flat);
        ++S.n.restores;
        return;
    }
    ++S.n.unsaved; /* the caller asks for the GE's own state then */
}
void kz_live_save(uint32_t context) { save(context); }
void kz_live_restore(uint32_t context) { restore(context); }
static void walk(void) {
    const uint32_t a = now();
    KZ_PHASE(KZ_AT_CAPTURE, 2);
    while (S.queued) {
        S.flat.calleds = S.calleds;
        KzList *const l = &S.queue[0].l;
        if (l->context && !l->saved) { save(l->context); l->saved = 1; }
        const uint32_t before = S.flat.words;
        const KzWalk w = kz_walk(&S.queue[0].l, &S.flat, S.m.ram, KZ_RAM_BASE, S.m.ram_bytes, MOST);
        S.walked += S.flat.words - before;
        if (w == KZ_STALLED || w == KZ_PAUSED) break;
        if (w != KZ_FINISHED) { S.list_bad = 1; ++S.n.bad_lists; }
        if (l->context) restore(l->context);
        --S.queued;
        memmove(&S.queue[0], &S.queue[1], S.queued * sizeof S.queue[0]);
    }
    S.us_walk += now() - a;
    KZ_PHASE(KZ_AT_CAPTURE, 1);
}
void kz_live_reset(void) {
    memset(&S.ge, 0, sizeof S.ge);
    S.queued = S.calleds = S.saveds = S.next_saved = 0; S.flat.base = S.flat.vaddr = S.flat.iaddr = 0;
    memset(S.keep, 0, offsetof(KzKeep, room));
    next_flat();
    S.holds[0] = S.holds[1] = ~0u; /* another game's */
}
void kz_live_state(const uint32_t *words) {
    kz_ge_from(&S.ge, &S.flat, words);
    if (S.flat.words + 2u < S.flat.room) kz_ge_words(&S.ge, &S.flat); /* the draws after it have it too */
}
static void lose(uint32_t who, uint32_t target, uint32_t number) {
    uint32_t i = S.lost[who][0].target == target ? 0u : S.lost[who][1].target == target ? 1u : S.lose[who]++ & 1u;
    S.lost[who][i].target = target; S.lost[who][i].number = number;
}
static uint32_t lost(uint32_t target) {
    uint32_t newest = 0;
    for (uint32_t w = 0; w < 3u; ++w) for (uint32_t i = 0; i < 2u; ++i) if (S.lost[w][i].target == target && S.lost[w][i].number > newest) newest = S.lost[w][i].number;
    return newest;
}
void kz_live_enqueue(uint32_t address, uint32_t stall, int32_t id, int head, uint32_t context) {
    if (id < 0) return;
    if (S.queued == QUEUE) { S.list_bad = 1; ++S.n.bad_lists; return; }
    const uint32_t at = head ? 0u : S.queued;
    if (head) memmove(&S.queue[1], &S.queue[0], S.queued * sizeof S.queue[0]);
    kz_list_start(&S.queue[at].l, address, stall);
    S.queue[at].id = id; S.queue[at].l.context = context;
    ++S.queued;
    if (!S.began) {
        S.began = now() | 1u;
        const uint32_t since = S.began - S.flipped;
        if (since > PAUSE) S.watching = AFTER;
        if (S.watching) {
            S.flat.watch = (KzTexWatch *)(void *)(S.lists[S.walking].kept + KEPT - WATCH);
            S.flat.watch->n = S.flat.watch->last = 0; S.gap = since / 1000u + 1u; --S.watching;
        }
    }
    if (!at) walk();
}
void kz_live_stall(int32_t id, uint32_t stall) {
    for (uint32_t i = 0; i < S.queued; ++i) if (S.queue[i].id == id) {
        S.queue[i].l.stall = stall & 0x0fffffffu;
        if (!i) walk();
        return;
    }
}
void kz_live_called(uint32_t address, const uint32_t words[3]) {
    address &= 0x0fffffffu;
    uint32_t i = 0;
    while (i < S.calleds && S.called[i].address != address) ++i;
    if (i == CALLED) return;
    if (i == S.calleds) ++S.calleds;
    S.called[i].address = address; memcpy(S.called[i].words, words, 12);
}
void kz_live_flip(uint32_t address) {
    for (uint32_t i = 0; i < S.queued; ++i) S.queue[i].l.paused = 0;
    walk();
    if (!S.walked) return; /* the same picture once more */
    S.flipped = now();
    KZ_PHASE(KZ_AT_CAPTURE, 8);
    kz_keep_over(S.keep, S.m.ram, KZ_RAM_BASE); S.n.rewritten = S.keep->rewritten; memcpy(S.n.why, S.keep->why, sizeof S.n.why);
    Flat *f = &S.lists[S.walking];
    f->count = S.flat.words; f->target = address & 0x1fffffu; f->number = ++S.number; f->bad = S.list_bad; f->us = S.us_walk; f->at = now(); f->gap = S.gap; f->began = S.began;
    ++S.n.frames;
    S.n.kept = S.keep->copied; S.n.sources = S.keep->sources; S.n.lost = S.keep->lost; S.n.full = S.keep->full;
    const uint32_t old = __atomic_exchange_n(&S.flat_box, S.walking | FRESH, __ATOMIC_ACQ_REL);
    if (old & FRESH) { ++S.n.dropped; lose(0, S.lists[old & 0xffu].target, S.lists[old & 0xffu].number); }
    else sceKernelSignalSema(S.given, 1); /* else the signal is still there */
    S.walking = old & 0xffu;
    S.calleds = 0;
    next_flat();
    KZ_PHASE(KZ_AT_CAPTURE, 1);
}
void kz_live_vram(uint32_t used[64]) {
    for (uint32_t i = 0; i < 64u; ++i) used[i] = __atomic_exchange_n(&S.vram_used[i], 0u, __ATOMIC_RELAXED);
}

static int gpu_behind(uint32_t picture) { return (int32_t)(S.m.notify[1] - picture) < 0; }

/* ---- groups, on two cores ---- */

static void vram_range(uint32_t *used, uint32_t address, uint32_t bytes) {
    address &= 0x0fffffffu;
    if (address < 0x04000000u || address >= 0x04800000u || !bytes) return;
    address &= KZ_VRAM - 1u;
    uint32_t last = address + bytes - 1u;
    if (last >= KZ_VRAM) last = KZ_VRAM - 1u;
    for (uint32_t k = address >> 10; k <= last >> 10; ++k) used[k >> 5] |= 1u << (k & 31u);
}
/* What textures and palettes in video memory the picture reads: the PSP's side copies those. */
static void vram_read(const Slot *s) {
    static const uint8_t bits[16] = { 16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8 };
    uint32_t used[64] = { 0 }, last = ~0u;
    for (uint32_t i = 0; i < s->stats.groups; ++i) {
        const KzGroup *g = &s->groups[i];
        const uint32_t *r = s->pool + g->state;
        uint32_t column;
        if (i + 4u < s->stats.groups && g[4].state != g[3].state) {
            const uint32_t *const ahead = s->pool + g[4].state;
            __builtin_prefetch(ahead + 0x1e); __builtin_prefetch(ahead + 0xa0); __builtin_prefetch(ahead + 0xa8); __builtin_prefetch(ahead + 0xb8); __builtin_prefetch(ahead + 0xc3); __builtin_prefetch(ahead + 0xd3);
        }
        if (!g->count || g->state == last || !(r[0x1e] & 1u) || (r[0xd3] & 1u)) continue;
        last = g->state;
        if (g->aux && (kz_plan_canvas(&s->plan, g->aux - 1u, r, &column) || kz_plan_main(&s->plan, g->aux - 1u, r))) continue; /* we drew it */
        const uint32_t format = r[0xc3] & 15u, levels = (r[0xc2] >> 16 & 7u) + 1u;
        for (uint32_t l = 0; l < levels; ++l) {
            const uint32_t address = (r[0xa0u + l] & 0xfffff0u) | (r[0xa8u + l] & 0x0f0000u) << 8;
            vram_range(used, address, ((r[0xa8u + l] & 0x7ffu) * bits[format] >> 3) << (r[0xb8u + l] >> 8 & 15u));
        }
        if (format >= 4u && format <= 7u) vram_range(used, (r[KZ_CLUT_LOW] & 0xfffff0u) | (r[KZ_CLUT_HIGH] & 0x0f0000u) << 8, 1024u);
    }
    for (uint32_t i = 0; i < 64u; ++i) if (used[i]) __atomic_fetch_or(&S.vram_used[i], used[i], __ATOMIC_RELAXED);
}
/* The indices that are left, to where the GPU reads them, while this core still has them near:
 * the memory there isn't cached, and Need for Speed makes 360,000 of them. */
static void hand_over(const Slot *s, uint32_t at, uint32_t to) {
    uint32_t from = 0, end = 0; /* one run, of groups that follow each other closely */
    for (;; ++at) {
        const KzGroup *const g = at < to ? &s->groups[at] : NULL;
        if (g && !g->count) continue;
        if (g && end && g->first >= end && g->first - end <= 32u) { end = g->first + g->count; continue; }
        if (end) {
            from &= ~3u; /* both begin at a multiple of 8 bytes */
            kz_fetch((uint8_t *)(s->index + from), (const uint8_t *)(S.scratch + from), (end - from) * 2u);
        }
        if (!g) return;
        from = g->first; end = from + g->count;
    }
}
static int culling(SceSize bytes, void *data) {
    (void)bytes; (void)data;
    for (;;) {
        if (sceKernelWaitSema(S.look, 1, NULL) < 0) return 0;
        Slot *const s = S.looking;
        KzOut out = s->out; /* the other core only adds to what it points to */
        KzCull c = { 0 };
        uint32_t at = 0, busy = 0;
        ++S.boxes->picture;
        for (;;) {
            const uint32_t have = __atomic_load_n(&S.done, __ATOMIC_ACQUIRE), to = have & ~KZ_ALL_DONE;
            if (to - at >= BATCH || (to > at && (have & KZ_ALL_DONE))) { /* each time costs its view anew, and each wait a turn of the core */
                const uint32_t a = now();
                KZ_PHASE(KZ_AT_CULL, 1);
                kz_cull_part_of(&out, at, to, S.m.ram, S.m.ram_bytes, KZ_RAM_BASE, S.boxes, &c);
                KZ_PHASE(KZ_AT_CULL, 5);
                hand_over(s, at, to);
                KZ_PHASE(KZ_AT_CULL, 0);
                busy += now() - a;
                at = to;
            } else if (have & KZ_ALL_DONE) break;
            else sceKernelDelayThread(500);
        }
        s->cull = c;
        S.n.us_cull = busy; S.n.scanned = c.scanned; S.n.looked = c.looked; S.n.known = c.known; S.n.near = c.near;
        sceKernelSignalSema(S.looked, 1);
    }
}
/* ---- one frame to a file, asked for by the tests ---- */
#ifdef KZ_LIVE_LIBC
enum { TOO_LATE = 0x7fffffff }; /* the test's own frames wait */
#else
enum { TOO_LATE = 100 * 1000 }; /* us */
#endif
enum { PAGE = 4096, PAGES = 64 * 1024 * 1024 / PAGE };
static struct { char path[48]; uint32_t wanted, marks[PAGES / 32u]; } D;
void kz_live_dump(const char *path) {
    if (__atomic_load_n(&D.wanted, __ATOMIC_ACQUIRE)) return;
    uint32_t n = 0;
    while (path[n] && n + 1u < sizeof D.path) { D.path[n] = path[n]; ++n; }
    D.path[n] = 0;
    __atomic_store_n(&D.wanted, 1u, __ATOMIC_RELEASE);
}
static void mark(uint32_t a, uint32_t bytes) {
    a &= 0x0fffffffu;
    if (a < KZ_RAM_BASE || !bytes || a - KZ_RAM_BASE >= S.m.ram_bytes) return;
    a -= KZ_RAM_BASE;
    if (bytes > S.m.ram_bytes - a) bytes = S.m.ram_bytes - a;
    for (uint32_t p = a / PAGE; p <= (a + bytes - 1u) / PAGE && p < PAGES; ++p) D.marks[p >> 5] |= 1u << (p & 31u);
}
/* The memory first, which the game goes on using; dump_check.c reads it. */
static void dump(const Flat *f, const Slot *s) {
    static uint32_t r[256];
    static const uint8_t bits[16] = { 16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8, 8, 8, 8, 8, 8 };
    uint32_t vaddr = 0, iaddr = 0, pages = 0;
    memset(D.marks, 0, sizeof D.marks); memset(r, 0, sizeof r);
    for (uint32_t i = 0; i < f->count; ++i) {
        const uint32_t op = f->words[i] >> 24, v = f->words[i] & 0xffffffu;
        r[op] = v;
        if (op == 0x01u) vaddr = (r[0x10] & 0x0f0000u) << 8 | v;
        else if (op == 0x02u) iaddr = (r[0x10] & 0x0f0000u) << 8 | v;
        else if (op == 0xc4u) mark((r[KZ_CLUT_HIGH] & 0x0f0000u) << 8 | (r[KZ_CLUT_LOW] & 0xfffff0u), 1024u);
        else if (op == 0xeau) mark((r[0xb3] & 0x0f0000u) << 8 | (r[0xb2] & 0xfffff0u), ((r[0xeb] >> 10 & 511u) + (r[0xee] >> 10 & 1023u) + 1u) * (r[0xb3] & 2047u) * 4u);
        else if (op >= 0x04u && op <= 0x06u) {
            const uint32_t n = op == 0x04u ? v & 0xffffu : (v & 255u) * (v >> 8 & 255u), it = r[0x12] >> 11 & 3u, size = kzodg_cpu_vtype_size(r[0x12], NULL);
            uint32_t most = n ? n - 1u : 0u, left = 0;
            if (it && n) {
                const uint8_t *const at = kz_there(&s->out, S.m.ram, S.m.ram_bytes, KZ_RAM_BASE, iaddr, &left);
                mark(iaddr, n * it); most = 0;
                for (uint32_t k = 0; at && k < n && (k + 1u) * it <= left; ++k) { const uint32_t x = it == 1u ? at[k] : ((const uint16_t *)(const void *)at)[k]; if (x > most) most = x; }
                iaddr += n * it;
                mark(vaddr, (most + 1u) * size);
            } else { mark(vaddr, n * size); vaddr += n * size; }
            if (r[0x1e] & 1u) for (uint32_t k = 0; k <= (r[0xc2] >> 16 & 7u); ++k)
                mark((r[0xa8u + k] & 0x0f0000u) << 8 | (r[0xa0u + k] & 0xfffff0u), ((r[0xa8u + k] & 2047u) << (r[0xb8u + k] >> 8 & 15u)) * bits[r[0xc3] & 15u] / 8u);
        }
    }
    for (uint32_t p = 0; p < PAGES; ++p) pages += D.marks[p >> 5] >> (p & 31u) & 1u;
    const SceUID fd = sceIoOpen(D.path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return;
    const uint32_t head[16] = { 0x32445a4bu, S.m.ram_bytes, f->count, f->target, s->stats.groups, s->stats.pool_words, s->stats.indices, s->stats.corner_bytes,
        KEPT, pages, KZ_RAM_BASE, sizeof(KzGroup), PAGE, sizeof D.marks, f->number, KZ_VRAM };
    sceIoWrite(fd, head, sizeof head);
    sceIoWrite(fd, D.marks, sizeof D.marks);
    for (uint32_t p = 0; p < PAGES; ) {
        uint32_t q = p;
        while (q < PAGES && q - p < 64u && (D.marks[q >> 5] >> (q & 31u) & 1u)) ++q;
        if (q == p) { ++p; continue; }
        sceIoWrite(fd, S.m.ram + p * PAGE, (q - p) * PAGE);
        p = q;
    }
    sceIoWrite(fd, f->words, f->count * 4u);
    sceIoWrite(fd, s->groups, s->stats.groups * sizeof(KzGroup));
    sceIoWrite(fd, s->clears, sizeof(KzClears));
    sceIoWrite(fd, s->pool, s->stats.pool_words * 4u);
    sceIoWrite(fd, s->index, s->stats.indices * 2u);
    sceIoWrite(fd, s->corner, s->stats.corner_bytes);
    sceIoWrite(fd, s->kept, KEPT);
    sceIoWrite(fd, S.m.vram, KZ_VRAM);
    sceIoClose(fd);
}

static int grouping(SceSize bytes, void *data) {
    (void)bytes; (void)data;
    for (;;) {
        if (sceKernelWaitSema(S.given, 1, NULL) < 0) return 0;
        const uint32_t got = __atomic_exchange_n(&S.flat_box, S.grouping_list, __ATOMIC_ACQ_REL);
        S.grouping_list = got & 0xffu;
        if (!(got & FRESH)) continue;
        Flat *f = &S.lists[S.grouping_list];
        Slot *s = &S.slot[S.grouping_slot];
        uint8_t *const free_one = s->kept;
        const uint32_t a = now();
        s->kept = f->kept; f->kept = free_one; /* nobody draws with the slot's old one any more */
        s->out = (KzOut){ s->transfers, TRANSFERS, s->groups, GROUPS, S.scratch, INDICES, s->pool, POOL, S.corners, CORNERS, &S.done, s->kept, KEPT, &s->plan, s->clears };
        S.done = 0; S.looking = s;
        sceKernelSignalSema(S.look, 1);
        const KzVertices memory = { S.m.ram, s->kept, KZ_RAM_BASE, S.m.ram_bytes, KZ_OWN_BASE, KEPT };
        KZ_PHASE(KZ_AT_GROUP, 1);
        kz_plan(&s->plan, &S.uploads, f->words, f->count, f->target, &memory);
        S.n.us_plan = now() - a;
        KZ_PHASE(KZ_AT_GROUP, 2);
        kz_group(f->words, f->count, S.m.ram, S.m.ram_bytes, KZ_RAM_BASE, f->target, 1, &S.work, &s->out, &s->stats);
        __atomic_store_n(&S.done, S.done | KZ_ALL_DONE, __ATOMIC_RELEASE); /* also when it gave up */
        KZ_PHASE(KZ_AT_GROUP, 0);
        sceKernelWaitSema(S.looked, 1, NULL);
        s->out.done = NULL;
        KZ_PHASE(KZ_AT_GROUP, 4);
        memcpy(s->corner, S.corners, s->stats.corner_bytes);
        KZ_PHASE(KZ_AT_GROUP, 5);
        s->out.index = s->index; s->out.corner = s->corner;
        s->number = f->number; s->at = f->at; s->target = f->target; s->gap = f->gap; s->began = f->began;
        uint32_t drawn = 0, last = ~0u;
        s->fill = 1;
        for (uint32_t i = 0; i < s->stats.groups; ++i) if (s->groups[i].count && !(s->groups[i].aux && !s->plan.pass[s->groups[i].aux - 1u].main)) {
            ++drawn;
            if (i + 6u < s->stats.groups) __builtin_prefetch(s->pool + s->groups[i + 6u].state + 0xd3u);
            if (s->groups[i].state != last && kz_clears_all(s->pool + s->groups[i].state)) s->fill = 0;
            last = s->groups[i].state;
        }
        s->ours = drawn && !s->stats.overflow && !f->bad;
        if (s->stats.overflow) ++S.n.overflowed;
        else if (!drawn) ++S.n.no_picture;
        if (s->ours) vram_read(s);
        if (__atomic_load_n(&D.wanted, __ATOMIC_ACQUIRE) && s->ours) { dump(f, s); __atomic_store_n(&D.wanted, 0u, __ATOMIC_RELEASE); }
        S.n.words = f->count; S.n.groups = s->stats.groups; S.n.indices = s->stats.indices; S.n.pool = s->stats.pool_words; S.n.corners = s->stats.corner_bytes;
        S.n.us_walk = f->us; S.n.us_group = now() - a;
        KZ_PHASE(KZ_AT_GROUP, 0);
        const uint32_t old = __atomic_exchange_n(&S.slot_box, S.grouping_slot | FRESH, __ATOMIC_ACQ_REL);
        S.grouping_slot = old & 0xffu;
        if (old & FRESH) lose(1, S.slot[S.grouping_slot].target, S.slot[S.grouping_slot].number);
    }
}

/* How long the GPU has each picture: from when it was given, or the one before was done. */
static int timing(SceSize bytes, void *data) {
    (void)bytes; (void)data;
    uint32_t last = now();
    for (;;) {
        if (sceKernelWaitSema(S.gave, 1, NULL) < 0) return 0;
        if (S.peek) { /* one picture closely, from its beginning */
            const uint32_t picture = S.gave_picture;
            uint32_t before = S.peek_from, at = S.gave_at, k = 0, us[24];
            if ((int32_t)(last - at) > 0) at = last;
            for (int done = 0; !done; ) {
                done = !gpu_behind(picture);
                const uint32_t have = S.m.notify[2], t = now();
                for (; before != have && k < KZ_SCENES; ++before) us[k++] = t;
                if (done && k < KZ_SCENES) us[k++] = t;
                if (!done) sceKernelDelayThread(100);
            }
            sceKernelWaitSema(S.gave, 1, NULL); /* now it is all given, and counted */
            for (uint32_t i = 0; i < k; ++i) { /* from when it was given, or the one before was done */
                const uint32_t t = us[i], from = (int32_t)(S.peek_counts.gave[i] - at) > 0 ? S.peek_counts.gave[i] : at;
                S.n.scene_us[i] = (int32_t)(t - from) > 0 ? t - from : 0; at = t;
            }
            S.n.scenes = k; S.n.alphas = S.peek_counts.alphas; memcpy(S.n.scene_is, S.peek_counts.scene_is, 24);
            last = now(); S.peek_last = last; S.peek = 0;
            continue;
        }
        const uint32_t given = S.gave_at, picture = S.gave_picture;
        while (gpu_behind(picture)) sceKernelDelayThread(500);
        const uint32_t done = now();
        S.n.us_gpu = done - ((int32_t)(given - last) > 0 ? given : last);
        last = done;
    }
}

_Static_assert(!(TEXELS & 255) && !((CANVAS * KZ_CANVASES + CANVAS_DEPTH) & 255), "the depth after the textures");
int kz_live_open(const KzLiveMemory *m) {
    memset(&S, 0, sizeof S);
    S.holds[0] = S.holds[1] = ~0u;
    S.m = *m;
    uint8_t *p = m->surfaces;
    for (uint32_t i = 0; i < 3u; ++i, p += COLOR) S.color[i] = p;
    S.canvas = p; S.texels = S.canvas + KZ_CANVASES * CANVAS + CANVAS_DEPTH;
    /* The depth's place is the textures' too if it isn't needed. */
    S.depth = m->fast ? m->fast : S.texels + TEXELS;
    S.texel_bytes = m->fast ? TEXELS + COLOR : TEXELS;
    p = m->slots;
    uint8_t *c = m->cached;
    for (uint32_t i = 0; i < LISTS; ++i, c += LIST * 4u) S.lists[i].words = (uint32_t *)(void *)c;
    for (uint32_t i = 0; i < SLOTS; ++i) {
        Slot *s = &S.slot[i];
        s->index = (uint16_t *)(void *)p; s->corner = p + INDICES * 2u; p = s->corner + CORNERS;
        s->kept = p; p += KEPT;
        s->pool = (uint32_t *)(void *)c; c += POOL * 4u;
        s->groups = (KzGroup *)(void *)c; c += GROUPS * sizeof(KzGroup);
        s->clears = (KzClears *)(void *)c; c += sizeof(KzClears);
        s->transfers = (KzTransfer *)(void *)c; c += TRANSFERS * sizeof(KzTransfer);
    }
    for (uint32_t i = 0; i < LISTS; ++i, p += KEPT) S.lists[i].kept = p;
    c = (uint8_t *)(((uintptr_t)c + 63u) & ~(uintptr_t)63u);
    S.keep = (KzKeep *)(void *)c; c += (sizeof(KzKeep) + 63u) & ~63u;
    S.gather = c; c += GATHER;
    S.corners = c; c += CORNERS;
    S.uniforms = p;
    S.stage = c; c += STAGE;
    S.scratch = (uint16_t *)(void *)c; c += INDICES * 2u;
    S.boxes = (KzMeshes *)(void *)c;
    memset(S.boxes, 0, sizeof *S.boxes);
    memset(S.keep, 0, sizeof *S.keep);
    S.keep->vram = m->vram; S.keep->vram_ready = m->vram_ready;
    S.walking = 0; S.flat_box = 1; S.grouping_list = 2;
    S.grouping_slot = 0; S.slot_box = 1; S.spare[0] = 2; S.spare[1] = 3;
    kz_live_reset();
    S.given = sceKernelCreateSema("kz-given", 0, 0, 4, NULL);
    S.look = sceKernelCreateSema("kz-look", 0, 0, 1, NULL);
    S.looked = sceKernelCreateSema("kz-looked", 0, 0, 1, NULL);
    S.gave = sceKernelCreateSema("kz-gave", 0, 0, 2, NULL);
    if (S.gave < 0 || S.given < 0 || S.look < 0 || S.looked < 0) return -1;
    /* Just below Adrenaline's display thread (0xa0), which would wait for them otherwise; on whichever
     * of the three cores is free, as the game's own threads take turns on all of them. */
    const int cores = SCE_KERNEL_CPU_MASK_USER_0 | SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2;
    const SceUID a = sceKernelCreateThread("KzodgGroup", grouping, 0xa1, 0x8000, 0, cores, NULL);
    const SceUID b = sceKernelCreateThread("KzodgCull", culling, 0xa1, 0x8000, 0, cores, NULL);
    if (a < 0 || b < 0) return a < 0 ? a : b;
    const SceUID t = sceKernelCreateThread("KzodgTime", timing, 0x90, 0x1000, 0, cores, NULL);
    if (t >= 0) sceKernelStartThread(t, 0, NULL); /* only for the numbers */
    S.n.group_thread = a; S.n.cull_thread = b;
    const int rc = sceKernelStartThread(b, 0, NULL);
    return rc < 0 ? rc : sceKernelStartThread(a, 0, NULL);
}

/* ---- "draw" ---- */

int kz_live_draw_open(SceGxmShaderPatcher *patcher) {
    int rc;
    for (uint32_t i = 0; i < 3u; ++i) if ((rc = sceGxmColorSurfaceInit(&S.surface[i], SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
        SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, KZ_W, KZ_H, KZ_PITCH, S.color[i])) != 0) return rc;
    if ((rc = sceGxmDepthStencilSurfaceInit(&S.ds, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, KZ_PITCH, S.depth, NULL)) != 0) return rc;
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&S.ds, 0.0f); /* the PSP's depth 0 */
    SceGxmRenderTargetParams rt;
    memset(&rt, 0, sizeof rt);
    rt.width = KZ_W; rt.height = KZ_H; rt.scenesPerFrame = 8; rt.driverMemBlock = -1; rt.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    if ((rc = sceGxmCreateRenderTarget(&rt, &S.rt)) != 0) return rc;
    if ((rc = kz_canvases_open(&S.canvases, S.canvas, S.canvas + KZ_CANVASES * CANVAS)) != 0) return rc;
    if ((rc = sceGxmDepthStencilSurfaceInit(&S.canvases.stencil, SCE_GXM_DEPTH_STENCIL_FORMAT_S8, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, KZ_PITCH, NULL, S.depth)) != 0) return rc;
    S.m.notify[0] = S.m.notify[1] = S.m.notify[2] = 0;
    if ((rc = kz_render_open(patcher, S.texels, S.texel_bytes)) != 0) return rc;
    S.opened = 1;
    return 0;
}

#ifdef KZ_PHASES
volatile uint8_t kz_phase_now[KZ_THREADS];
static uint32_t phase_seen[KZ_THREADS][KZ_PHASE_KINDS]; /* the looking thread's */
void kz_live_phase(uint32_t n) { kz_phase_now[KZ_AT_CAPTURE] = (uint8_t)n; }
void kz_live_look(void) {
    kz_phase_now[KZ_AT_DRAW] = (uint8_t)kz_render_at[1];
    for (uint32_t t = 0; t < KZ_THREADS; ++t) if (kz_phase_now[t] < KZ_PHASE_KINDS) ++phase_seen[t][kz_phase_now[t]];
}
void kz_live_looked(uint32_t to[KZ_THREADS][KZ_PHASE_KINDS]) { memcpy(to, phase_seen, sizeof phase_seen); memset(phase_seen, 0, sizeof phase_seen); }
#else
void kz_live_phase(uint32_t n) { (void)n; }
void kz_live_look(void) {}
void kz_live_looked(uint32_t to[KZ_THREADS][KZ_PHASE_KINDS]) { memset(to, 0, sizeof(uint32_t[KZ_THREADS][KZ_PHASE_KINDS])); }
#endif

int kz_live_draw(SceGxmContext *ctx, const void **pixels, uint32_t *number) {
    if (!S.opened) return -1;
    if (!(__atomic_load_n(&S.slot_box, __ATOMIC_ACQUIRE) & FRESH)) return 0;
    /* The older of the two slots goes back: the GPU has to be done with it. */
    if (gpu_behind(S.slot[S.spare[0]].issued)) { ++S.n.behind; return 0; }
    const uint32_t got = __atomic_exchange_n(&S.slot_box, S.spare[0], __ATOMIC_ACQ_REL) & 0xffu;
    S.spare[0] = S.spare[1]; S.spare[1] = got;
    Slot *s = &S.slot[got];
    *number = s->number;
    if (!s->ours) { if (s->stats.overflow) lose(2, s->target, s->number); return ++S.others < 4u ? 0 : 2; } /* a frame may be drawn elsewhere first; a movie has none for long */
    const KzMemory m = { S.m.ram, S.m.ram_bytes, S.m.vram, NULL, 0, NULL, 0, 1, S.gather, GATHER };
    ++S.pictures;
    const SceGxmNotification v = { &S.m.notify[0], S.pictures }, f = { &S.m.notify[1], S.pictures };
    const uint32_t to = S.shown ^ 1u;
    /* A list that doesn't clear draws over what its buffer held: our picture for the same buffer. But if a
     * frame for it was never drawn, we were too slow, ours is older than that: Medal of Honor clears each of
     * its two buffers once and then shows a loading screen, which flickered with the old menu in one of them.
     * Then, and where the list is as long as the last one, the picture shown now is the better guess. */
    const int whole = S.holds[to] == s->target && (int32_t)(lost(s->target) - S.held_number[to]) <= 0 && s->stats.pool_words != S.last_pool;
    const uint32_t held = whole ? to : S.holds[S.shown] != ~0u ? S.shown : 2u;
    S.last_pool = s->stats.pool_words;
    const uint32_t *const before = held < 2u ? (const uint32_t *)(const void *)S.color[held] : NULL;
    S.holds[to] = ~0u;
    const KzTarget t = { ctx, S.rt, &S.surface[to], &S.surface[2], (const uint32_t *)(const void *)S.color[to], (const uint32_t *)(const void *)S.color[2], &S.ds, S.uniforms + (S.pictures & 1u) * UNIFORMS, UNIFORMS, 1, 0, s->fill, 0, before, &v, &f, &S.canvases, &S.m.notify[2], &S.scene_value };
    KzCounts c;
    const uint32_t a = now();
    s->issued = S.pictures;
#ifdef KZ_UNMEASURED
    const int peek = 0; /* only for the numbers' file, which the fast build doesn't write */
#else
    const int peek = !S.peek && a - S.peek_last > 4000000u;
#endif
    if (peek) { S.gave_at = a; S.gave_picture = S.pictures; S.peek_from = S.scene_value; S.peek = 1; sceKernelSignalSema(S.gave, 1); }
    /* Two of these are enough: the GPU was done with the picture before the last above. */
    int rc = kz_render_scene(&t, &m, &s->out, &s->stats, &c);
    if (rc == -33) { /* no room for another texture: once more, with none kept (films fill it in a few pictures) */
        sceGxmFinish(ctx); kz_render_forget(); ++S.n.forgot;
        rc = kz_render_scene(&t, &m, &s->out, &s->stats, &c);
    }
    S.n.us_issue = now() - a; S.n.us_age = now() - s->at;
    S.n.no_vertices = c.no_vertices; S.n.no_texture = c.no_texture; S.n.no_corners = c.no_corners; S.n.gathered = c.gathered; memcpy(S.n.tex, c.tex, sizeof c.tex);
    S.n.draws = c.draws; S.n.skipped = c.skipped; S.n.missing |= c.missing; S.n.passes = c.passes; S.n.mains = c.mains; S.n.deep = c.deep; S.n.texels = kz_render_texel_bytes(); S.n.uniforms = c.uniform_bytes;
    S.n.made = c.converted; S.n.made_bytes = c.converted_bytes; S.n.palettes = c.palettes; S.n.read_bytes = c.hashed_bytes; memcpy(S.n.most, c.most, sizeof c.most);
    if (peek) { S.peek_counts = c; sceKernelSignalSema(S.gave, 1); }
    /* As the display's own scenes expect it. */
    sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xffu, 0xffu);
    if (rc) {
        sceGxmFinish(ctx); S.m.notify[1] = S.pictures;
        if (rc == -33) { kz_render_forget(); ++S.n.forgot; return ++S.crowded < 3u ? 0 : 2; } /* no room for another texture: the next picture starts with none */
        ++S.n.failed; S.n.last_error = (uint32_t)rc; lose(2, s->target, s->number);
        return -2;
    }
    if (!c.draws) { lose(2, s->target, s->number); return ++S.others < 4u ? 0 : 2; } /* nothing of it could be drawn: no picture of ours */
    S.others = 0;
    if (!S.peek) { S.gave_at = now(); S.gave_picture = S.pictures; sceKernelSignalSema(S.gave, 1); }
    S.crowded = 0;
    /* A new scene's textures take a while, and the game doesn't wait: what it has changed in its memory
     * by then is in the picture. The one before stays, and the next, a moment later, has them all. */
    S.late = S.n.us_issue > TOO_LATE && !S.late;
    uint32_t changed = 0, one = 0;
    if (s->gap) {
        const KzTexWatch *const w = (const KzTexWatch *)(const void *)(s->kept + KEPT - WATCH);
        changed = kz_tex_watch_changed(w, S.m.ram, KZ_RAM_BASE, &one);
        S.loaded = changed && S.loaded < 2u ? S.loaded + 1u : 0u;
        const uint32_t is[12] = { s->gap - 1u, s->at - s->began, S.n.us_age - S.n.us_issue, S.n.us_issue, c.draws, c.converted, w->n, changed, one, s->target, s->number, (uint32_t)(!S.late && !S.loaded) | s->fill << 1 | (uint32_t)whole << 2 };
        memcpy(S.n.after[S.n.watched++ % KZ_AFTER], is, sizeof is);
    } else S.loaded = 0;
    if (S.late || S.loaded) { lose(2, s->target, s->number); return 0; }
    ++S.n.drawn;
    S.shown = to; S.holds[to] = s->target; S.held_number[to] = s->number;
    *pixels = S.color[to];
    return 1;
}

void kz_live_numbers(KzLiveNumbers *n) {
    *n = S.n;
    n->alive = kz_render_at[1] * 10000u + kz_render_at[0];
}

#ifdef KZ_LIVE_LIBC
/* The last picture again, alone on the GPU: the time of each scene and of all. `issue`:
 * what the CPU needed to give each. */
static volatile uint32_t stamp[256], stamped; /* when each scene was done, by a thread of its own */
static int stamping(SceSize bytes, void *data) {
    (void)bytes; (void)data;
    for (uint32_t seen = S.m.notify[2]; S.opened; sceKernelDelayThread(50))
        for (const uint32_t have = S.m.notify[2], t = now(); seen != have; stamped = seen) stamp[++seen & 255u] = t;
    return 0;
}
int kz_live_again(SceGxmContext *ctx, uint32_t issue[24], uint32_t us[24], uint8_t is[24], uint32_t *scenes) {
    Slot *s = &S.slot[S.spare[1]];
    const KzMemory m = { S.m.ram, S.m.ram_bytes, S.m.vram, NULL, 0, NULL, 0, 1, S.gather, GATHER };
    ++S.pictures;
    const SceGxmNotification v = { &S.m.notify[0], S.pictures }, f = { &S.m.notify[1], S.pictures };
    const uint32_t to = S.shown ^ 1u, from = S.scene_value;
    const KzTarget t = { ctx, S.rt, &S.surface[to], &S.surface[2], (const uint32_t *)(const void *)S.color[to], (const uint32_t *)(const void *)S.color[2], &S.ds, S.uniforms + (S.pictures & 1u) * UNIFORMS, UNIFORMS, 0, 0, s->fill, 0, NULL, &v, &f, &S.canvases, &S.m.notify[2], &S.scene_value };
    KzCounts c;
    static SceUID thread = -1;
    if (thread < 0) {
        thread = sceKernelCreateThread("KzodgStamp", stamping, 0x50, 0x1000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (thread < 0 || sceKernelStartThread(thread, 0, NULL) < 0) return -1;
        sceKernelDelayThread(1000);
    }
    uint32_t at = now(), k = 0;
    const int rc = kz_render_scene(&t, &m, &s->out, &s->stats, &c);
    if (rc) { sceGxmFinish(ctx); return rc; }
    const uint32_t begun = now();
    while (gpu_behind(S.pictures) && now() - begun < 2000000u) sceKernelDelayThread(50);
    const uint32_t end = now(), to_come = S.scene_value;
    if (gpu_behind(S.pictures)) return -2;
    while (stamped != to_come && now() - end < 100000u) sceKernelDelayThread(50);
    for (uint32_t i = from + 1u; i != to_come + 1u && k < 23u; ++i) us[k++] = stamp[i & 255u];
    us[k++] = end;
    /* A scene's own time: from when it was given or the one before was done. */
    for (uint32_t i = 0, before = at, gave = at; i < k; ++i) {
        const uint32_t done = us[i], from_here = (int32_t)(c.gave[i] - before) > 0 ? c.gave[i] : before;
        us[i] = (int32_t)(done - from_here) > 0 ? done - from_here : 0;
        issue[i] = c.gave[i] - gave;
        before = done; gave = c.gave[i];
    }
    memcpy(is, c.scene_is, 24);
    *scenes = k;
    return 0;
}
#endif
