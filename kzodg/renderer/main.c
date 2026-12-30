/* SPDX-License-Identifier: GPL-3.0-or-later */
/* KZODG M1: draws the main picture of recorded PSP frames at 960x544, without
 * a game. For each recording: the picture itself against the PSP-sized one,
 * the time of each step alone, then both CPU halves on two cores as a game
 * would run them. No wait is without an end, and each step is in the log
 * before it starts. */
#include "../probes/app/probe_common.h"
#include "kz_cull.h"
#include "kz_render.h"
#include <malloc.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef FOR_VITA3K_BUILD /* the largest of the recorded frames fit */
enum { POOL = 2048 * 1024, INDICES = 512 * 1024, CORNERS = 2048 * 1024 };
#else
enum { POOL = 512 * 1024, INDICES = 384 * 1024, CORNERS = 1536 * 1024 };
#endif
enum { SLOTS = 3, GROUPS = 8192, UNIFORMS = 1536 * 1024, TRANSFERS = 2048,
       TEXELS = 12 * 1024 * 1024, NOTE_V = 8, NOTE_F = 9, PATIENCE = 5000000, REPS = 32 };

#ifdef FOR_VITA3K_BUILD
#define MEMORY (64u * 1024u * 1024u) /* also a whole game's, from dump_check.c */
#else
#define MEMORY (8u * 1024u * 1024u)
#endif
typedef struct { uint32_t magic, memory, rows, words, writes, blobs, address, display; } Header;
typedef struct {
    KzGroup *groups; uint32_t *pool; KzTransfer *transfers; uint32_t *list;
    ProbeBlock index, corner, uniforms;
    KzOut out; KzStats stats; KzCull cull;
    KzWork work;
} Slot;

static struct {
    Header h;
    ProbeBlock ram, texels, color[3], depth;   /* the third color: kz_render.h's `other` */
    uint8_t *vram, *vram_start, *blobs;
    KzWrite *writes;
    uint32_t *reference, *picture;
    Slot slot[SLOTS];
    SceGxmRenderTarget *rt;
    SceGxmColorSurface surface[3];
    SceGxmDepthStencilSurface ds;
    volatile uint32_t *nv, *nf;
    uint32_t pictures;            /* issued so far: the value their notifications get */
    uint32_t group_us[128], issue_us[128];
    SceUID ready, free;
    uint32_t count, start_value;
    volatile int stop, failed;
    SceUID look, looked;          /* the third core's: a picture to go through, and done */
    Slot *volatile looking;       /* NULL: no more */
    uint32_t done;                /* KzOut.done */
    uint32_t cull_us[128];
    uint16_t *scratch;            /* the grouping thread's indices */
    uint8_t *corners;             /* and the vertices it makes: both read back, so in memory that is cached */
    KzMeshes *boxes;               /* the grouping thread's */
    int fill;                     /* the list never clears the color: starts from black, as recorded */
} S;

int run_hang_hunt(const char *path); /* probe_pipe.c, built with KZ_HANG_HUNT */
static uint32_t now(void) { return (uint32_t)sceKernelGetProcessTimeWide(); }

/* The GPU or a thread is stuck: nothing may be freed or finished any more. */
static void give_up(const char *where) {
    probe_log("STUCK at=%s vertex=%u fragment=%u issued=%u\nDONE rc=-99 cleanup=0\n", where, (unsigned)*S.nv, (unsigned)*S.nf, (unsigned)S.pictures);
    probe_log_flush(); sceKernelExitProcess(1);
    for (;;) sceKernelDelayThread(1000000);
}
static void gpu_done(uint32_t value, const char *where) { if (probe_wait_notify(S.nf, value, PATIENCE) < 0) give_up(where); }

/* Says where everything stopped, when nothing has moved for a while: in GXM's own calls nothing else can. */
static struct { volatile uint32_t beat, check, rep, step; } W;
#define STEP_AT(s) do { W.step = (s); ++W.beat; } while (0)
/* Not the log: if that is what blocks, or the whole app was stopped, this file tells which. */
static void alive(uint32_t seconds, uint32_t still) {
    char line[256];
    const int n = snprintf(line, sizeof line, "ALIVE s=%u still=%u beat=%u check=%u rep=%u step=%u group=%u place=%u issued=%u vertex=%u fragment=%u log_retries=%u\n", (unsigned)seconds, (unsigned)still, (unsigned)W.beat,
        (unsigned)W.check, (unsigned)W.rep, (unsigned)W.step, (unsigned)kz_render_at[0], (unsigned)kz_render_at[1], (unsigned)S.pictures, S.nv ? (unsigned)*S.nv : 0u, S.nf ? (unsigned)*S.nf : 0u, (unsigned)probe_log_retries);
    const SceUID fd = sceIoOpen("ux0:data/kzodg_alive.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0) return;
    sceIoWrite(fd, line, (SceSize)n); sceIoClose(fd);
}
static int watching(SceSize bytes, void *data) {
    (void)bytes; (void)data;
    uint32_t last[5] = { 0 }, still = 0;
    for (uint32_t seconds = 1;; ++seconds) {
        sceKernelDelayThread(1000000);
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT); /* nobody presses a button here */
        if (!(seconds & 3u) || still) alive(seconds, still);
        const uint32_t is[5] = { W.beat, S.pictures, kz_render_at[0], kz_render_at[1], S.nv ? *S.nv + *S.nf : 0u };
        if (memcmp(is, last, sizeof is)) { memcpy(last, is, sizeof is); still = 0; continue; }
        if (++still < 20u) continue;
        probe_log("HUNG check=%u rep=%u step=%u group=%u place=%u issued=%u vertex=%u fragment=%u\nDONE rc=-98 cleanup=0\n", (unsigned)W.check, (unsigned)W.rep, (unsigned)W.step,
            (unsigned)kz_render_at[0], (unsigned)kz_render_at[1], (unsigned)S.pictures, S.nv ? (unsigned)*S.nv : 0u, S.nf ? (unsigned)*S.nf : 0u);
        probe_log_flush(); sceKernelExitProcess(1);
    }
    return 0;
}

static void cull(Slot *s) {
    KzCull c = { 0 };
    kz_cull(&s->out, &s->stats, S.ram.ptr, S.h.memory, KZ_RAM_BASE, S.boxes, &c);
    s->cull = c;
}
/* The indices are made in memory that is cached, and copied to the GPU's once. */
static void copy_indices(Slot *s) {
    memcpy(s->index.ptr, S.scratch, s->stats.indices * 2u);
    memcpy(s->corner.ptr, S.corners, s->stats.corner_bytes); s->out.corner = s->corner.ptr;
    s->out.index = s->index.ptr;
}
static void group(Slot *s) {
    s->out.index = S.scratch; s->out.corner = S.corners;
    memcpy(s->list, S.ram.ptr, S.h.words * 4u); /* the PSP's memory is not cached: read once */
    kz_group(s->list, S.h.words, S.ram.ptr, S.h.memory, KZ_RAM_BASE, S.h.address, 1, &s->work, &s->out, &s->stats);
    cull(s);
    copy_indices(s);
}
/* The same with the third core, which goes through the groups while they are made. */
static void group_on_two(Slot *s) {
    s->out.index = S.scratch; s->out.corner = S.corners;
    S.done = 0; s->out.done = &S.done; S.looking = s;
    sceKernelSignalSema(S.look, 1);
    memcpy(s->list, S.ram.ptr, S.h.words * 4u);
    kz_group(s->list, S.h.words, S.ram.ptr, S.h.memory, KZ_RAM_BASE, S.h.address, 1, &s->work, &s->out, &s->stats);
    s->out.done = NULL;
    SceUInt patience = PATIENCE;
    if (sceKernelWaitSema(S.looked, 1, &patience) < 0) give_up("third core");
}
static int looking(SceSize bytes, void *data) {
    (void)bytes; (void)data;
    for (uint32_t n = 0;;) {
        if (sceKernelWaitSema(S.look, 1, NULL) < 0) return 0;
        Slot *const s = S.looking;
        if (!s) return 0;
        const KzOut out = s->out; /* the other core only adds to what it points to */
        KzCull c = { 0 };
        uint32_t at = 0, busy = 0;
        ++S.boxes->picture;
        for (;;) {
            const uint32_t have = __atomic_load_n(&S.done, __ATOMIC_ACQUIRE), to = have & ~KZ_ALL_DONE;
            if (to > at) {
                const uint32_t a = now();
                kz_cull_part_of(&out, at, to, S.ram.ptr, S.h.memory, KZ_RAM_BASE, S.boxes, &c);
                busy += now() - a;
                at = to;
            } else if (have & KZ_ALL_DONE) break;
            else sceKernelDelayThread(100);
        }
        const uint32_t a = now();
        copy_indices(s);
        s->cull = c;
        if (n < 128u) S.cull_us[n++] = busy + now() - a;
        sceKernelSignalSema(S.looked, 1);
    }
}
static int issue(Slot *s, unsigned color, int check, int timed, KzCounts *c) {
    const KzMemory m = { S.ram.ptr, S.h.memory, S.vram, S.writes, S.h.writes, S.blobs, S.h.blobs, 0, NULL, 0 };
    ++S.pictures;
    const SceGxmNotification v = { .address = S.nv, .value = S.pictures }, f = { .address = S.nf, .value = S.pictures };
    const KzTarget t = { g_gpu.ctx, S.rt, &S.surface[color], &S.surface[2], S.color[color].ptr, S.color[2].ptr, &S.ds, s->uniforms.ptr, UNIFORMS, check, timed, S.fill, 0, &v, &f, NULL, NULL, NULL };
    return kz_render_scene(&t, &m, &s->out, &s->stats, c);
}

/* What GXM itself asks for a draw, and for what is set before it. */
static int draw_costs(const char *tag) {
    static const struct { const char *name; uint32_t kind; } way[] = {
        { "plain", 0u }, { "stream", 1u }, { "vertex_uniforms", 2u }, { "pixel_uniforms", 4u }, { "texture", 8u }, { "depth", 16u }, { "all", 31u },
        { "made_draw", 32u }, { "ready_draw", 64u }, { "ready_draw_vertex_uniforms", 66u }, { "ready_draw_all", 94u }, { "made_draw_all", 62u }, { "made_states", 32u | 128u }, { "made_states_depth", 48u | 128u },
    };
    for (unsigned w = 0; w < sizeof way / sizeof *way; ++w) {
        uint32_t us[5] = { 0 }, n = 400u;
        for (unsigned k = 0; k < 5u; ++k) {
            ++S.pictures;
            const SceGxmNotification v = { .address = S.nv, .value = S.pictures }, f = { .address = S.nf, .value = S.pictures };
            const KzTarget t = { g_gpu.ctx, S.rt, &S.surface[1], NULL, S.color[1].ptr, S.color[0].ptr, &S.ds, S.slot[0].uniforms.ptr, UNIFORMS, 0, 0, 0, 0, &v, &f, NULL, NULL, NULL };
            const int rc = kz_render_draw_cost(&t, way[w].kind, n, &us[k]);
            gpu_done(S.pictures, way[w].name);
            if (rc) { probe_log("M1_DRAW_COST tag=%s what=%s rc=%08x\n", tag, way[w].name, (unsigned)rc); us[0] = ~0u; break; }
        }
        if (us[0] == ~0u) continue;
        uint32_t least, middle, most;
        probe_stats_minmax_u32(us, 5u, &least, &middle, &most);
        probe_log("M1_DRAW_COST tag=%s what=%s draws=%u min_us=%u med_us=%u max_us=%u\n", tag, way[w].name, (unsigned)n, (unsigned)least, (unsigned)middle, (unsigned)most);
    }
    return 0;
}

static int part(SceUID fd, void *to, uint32_t bytes) {
    for (uint32_t at = 0; at < bytes;) {
        const uint32_t n = bytes - at > 1024u * 1024u ? 1024u * 1024u : bytes - at;
        if (sceIoRead(fd, (uint8_t *)to + at, n) != (int)n) return -1;
        at += n;
    }
    return 0;
}
static int load(const char *path) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return 1;
    int rc = -2;
    if (part(fd, &S.h, sizeof S.h) || S.h.magic != 0x314d5a4bu || S.h.memory > MEMORY || S.h.words > S.h.memory / 4u || S.h.writes > 65536u || S.h.blobs > 16u * 1024u * 1024u) goto done;
    rc = probe_alloc_block("kz-ram", S.h.memory + 256u, PROBE_MEM_MAIN_RW, &S.ram, NULL);
    if (rc) goto done;
    rc = -3;
    S.scratch = malloc(INDICES * 2u); S.corners = memalign(64, CORNERS);
    S.boxes = calloc(1, sizeof *S.boxes);
    S.vram = malloc(KZ_VRAM); S.vram_start = malloc(KZ_VRAM);
    S.writes = malloc(S.h.writes * sizeof(KzWrite) + 1u); S.blobs = malloc(S.h.blobs + 1u);
    S.reference = malloc(480u * 272u * 4u); S.picture = malloc(KZ_W * KZ_H * 4u);
    if (!S.scratch || !S.corners || !S.boxes || !S.vram || !S.vram_start || !S.writes || !S.blobs || !S.reference || !S.picture) goto done;
    if (part(fd, S.ram.ptr, S.h.memory) || part(fd, S.writes, S.h.writes * (uint32_t)sizeof(KzWrite)) || part(fd, S.blobs, S.h.blobs)
        || part(fd, S.vram_start, KZ_VRAM) || part(fd, S.reference, 480u * 272u * 4u)) goto done;
    memcpy(S.vram, S.vram_start, KZ_VRAM);
    rc = 0;
done:
    sceIoClose(fd);
    return rc;
}

static int open_all(void) {
    int rc;
    for (unsigned i = 0; i < SLOTS; ++i) {
        Slot *s = &S.slot[i];
        s->groups = malloc(GROUPS * sizeof(KzGroup)); s->pool = malloc(POOL * 4u); s->transfers = malloc(TRANSFERS * sizeof(KzTransfer));
        s->list = malloc(S.h.words * 4u + 4u);
        if (!s->groups || !s->pool || !s->transfers || !s->list) return -4;
        if ((rc = probe_alloc_block("kz-index", INDICES * 2u, PROBE_MEM_MAIN_RW, &s->index, NULL)) != 0) return rc;
        if ((rc = probe_alloc_block("kz-corner", CORNERS, PROBE_MEM_MAIN_RW, &s->corner, NULL)) != 0) return rc;
        if ((rc = probe_alloc_block("kz-uniform", UNIFORMS, PROBE_MEM_MAIN_RW, &s->uniforms, NULL)) != 0) return rc;
        s->out = (KzOut){ s->transfers, TRANSFERS, s->groups, GROUPS, s->index.ptr, INDICES, s->pool, POOL, s->corner.ptr, CORNERS, NULL, NULL, 0, NULL, malloc(sizeof(KzClears)) };
        if (!s->out.clears) return -4;
    }
    if ((rc = probe_alloc_block("kz-texels", TEXELS, PROBE_MEM_MAIN_RW, &S.texels, NULL)) != 0) return rc;
    if ((rc = probe_alloc_block("kz-depth", KZ_PITCH * KZ_H * 4u, PROBE_MEM_MAIN_RW, &S.depth, NULL)) != 0) return rc;
    for (unsigned i = 0; i < 3u; ++i) {
        if ((rc = probe_alloc_block("kz-color", KZ_PITCH * KZ_H * 4u, PROBE_MEM_MAIN_RW, &S.color[i], NULL)) != 0) return rc;
        if ((rc = sceGxmColorSurfaceInit(&S.surface[i], SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
            SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, KZ_W, KZ_H, KZ_PITCH, S.color[i].ptr)) != 0) return rc;
    }
    if ((rc = sceGxmDepthStencilSurfaceInit(&S.ds, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, KZ_PITCH, S.depth.ptr, NULL)) != 0) return rc;
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&S.ds, 0.0f); /* the PSP's depth 0 */
    SceGxmRenderTargetParams rt;
    memset(&rt, 0, sizeof rt);
    rt.width = KZ_W; rt.height = KZ_H; rt.scenesPerFrame = 8; rt.driverMemBlock = -1; rt.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    if ((rc = sceGxmCreateRenderTarget(&rt, &S.rt)) != 0) return rc;
    S.nv = sceGxmGetNotificationRegion() + NOTE_V; S.nf = sceGxmGetNotificationRegion() + NOTE_F;
    *S.nv = *S.nf = 0;
    return kz_render_open(g_gpu.patch, S.texels.ptr, TEXELS);
}
static void close_all(void) {
    if (S.nf && S.pictures) gpu_done(S.pictures, "close");
    probe_gpu_reset_context(); /* nothing the context still has bound may go before it is new */
    kz_render_close();
    if (S.rt) sceGxmDestroyRenderTarget(S.rt);
    ProbeBlock *const blocks[] = { &S.ram, &S.texels, &S.color[0], &S.color[1], &S.color[2], &S.depth };
    for (unsigned i = 0; i < sizeof blocks / sizeof blocks[0]; ++i) if (blocks[i]->ptr) probe_free_block(blocks[i]);
    for (unsigned i = 0; i < SLOTS; ++i) {
        Slot *s = &S.slot[i];
        if (s->index.ptr) probe_free_block(&s->index);
        if (s->corner.ptr) probe_free_block(&s->corner);
        if (s->uniforms.ptr) probe_free_block(&s->uniforms);
        free(s->groups); free(s->pool); free(s->transfers); free(s->list);
    }
    free(S.scratch); free(S.corners); free(S.boxes); free(S.vram); free(S.vram_start); free(S.writes); free(S.blobs); free(S.reference); free(S.picture);
    memset(&S, 0, sizeof S);
}

/* Recordings repeat their uploads before every draw. Once video memory holds
 * them all, and none of them would change a byte, the later pictures go
 * without: a game doesn't make these copies again. */
static uint32_t settle_uploads(void) {
    const uint32_t n = S.h.writes;
    for (uint32_t i = 0; i < n; ++i) for (uint32_t y = 0; y < S.writes[i].rows; ++y) {
        const KzWrite *w = &S.writes[i];
        const uint32_t to = (w->to & (KZ_VRAM - 1u)) + y * w->pitch, from = w->from + y * w->pitch;
        if (to + w->size <= KZ_VRAM && from + w->size <= S.h.blobs && memcmp(S.vram + to, S.blobs + from, w->size)) return 0;
    }
    S.h.writes = 0;
    return n;
}

static void show(unsigned color) {
    uint32_t *to = g_gpu.display[g_gpu.back];
    for (unsigned y = 0; y < KZ_H; ++y) memcpy(to + y * KZ_W, (const uint32_t *)S.color[color].ptr + y * KZ_PITCH, KZ_W * 4u);
    if (sceGxmDisplayQueueAddEntry(g_gpu.display_sync[g_gpu.back ^ 1u], g_gpu.display_sync[g_gpu.back], &g_gpu.display[g_gpu.back])) return;
    g_gpu.displayed = 1;
    g_gpu.back ^= 1u;
}

/* Against the picture at the PSP's size: each 2x2 of ours averaged. */
static uint32_t compare(const char *tag, unsigned color, const char *what) {
    const uint32_t *c = S.color[color].ptr;
    for (unsigned y = 0; y < KZ_H; ++y) memcpy(S.picture + y * KZ_W, c + y * KZ_PITCH, KZ_W * 4u);
    uint64_t sum = 0;
    uint32_t far = 0;
    for (unsigned y = 0; y < 272u; ++y) for (unsigned x = 0; x < 480u; ++x) {
        const uint32_t *p = S.picture + 2u * y * KZ_W + 2u * x, want = S.reference[y * 480u + x];
        uint32_t most = 0;
        for (unsigned k = 0; k < 24u; k += 8u) {
            const int have = (int)((p[0] >> k & 255u) + (p[1] >> k & 255u) + (p[KZ_W] >> k & 255u) + (p[KZ_W + 1u] >> k & 255u) + 2u) / 4;
            const uint32_t d = (uint32_t)abs(have - (int)(want >> k & 255u));
            sum += d;
            if (d > most) most = d;
        }
        far += most > 24u;
    }
    const uint32_t crc = probe_crc32((const uint8_t *)S.picture, KZ_W * KZ_H * 4u);
    probe_log("M1_PICTURE tag=%s what=%s crc=%08x mean_diff_x100=%u far_pixels=%u of 130560\n", tag, what, (unsigned)crc, (unsigned)(sum * 100u / (480u * 272u * 3u)), (unsigned)far);
    return crc;
}

static void counted(const char *tag, const char *what, const KzCounts *c) {
    probe_log("M1_COUNT tag=%s what=%s draws=%u skipped=%u missing=%04x states=%u vertex_programs=%u fragment_programs=%u textures=%u scissors=%u uniform_bytes=%u streams=%u\n"
              "M1_TEXTURE tag=%s what=%s looked_up=%u converted=%u converted_bytes=%u palettes=%u hashed_bytes=%u copied_bytes=%u us_texture=%u us_vertex=%u kept_bytes=%u remembered=%u us_pixel=%u us_draw=%u us_replay=%u\n",
        tag, what, (unsigned)c->draws, (unsigned)c->skipped, (unsigned)c->missing, (unsigned)c->states, (unsigned)c->vertex_programs, (unsigned)c->fragment_programs,
        (unsigned)c->textures, (unsigned)c->scissors, (unsigned)c->uniform_bytes, (unsigned)c->streams,
        tag, what, (unsigned)c->looked_up, (unsigned)c->converted, (unsigned)c->converted_bytes, (unsigned)c->palettes, (unsigned)c->hashed_bytes, (unsigned)c->copied_bytes,
        (unsigned)c->us_texture, (unsigned)c->us_vertex, (unsigned)kz_render_texel_bytes(), (unsigned)c->remembered, (unsigned)c->us_pixel, (unsigned)c->us_draw, (unsigned)c->us_replay);
}
static void timed(const char *tag, const char *what, uint32_t *us, unsigned n) {
    uint32_t least, middle, most;
    probe_stats_minmax_u32(us, n, &least, &middle, &most);
    probe_log("M1_TIME tag=%s what=%s n=%u min_us=%u med_us=%u max_us=%u\n", tag, what, n, (unsigned)least, (unsigned)middle, (unsigned)most);
}

/* The first half's thread: groups picture after picture, on the second core. */
static int grouping(SceSize bytes, void *data) {
    (void)bytes; (void)data;
    for (uint32_t n = 0; n < S.count && !S.stop; ++n) {
        SceUInt patience = PATIENCE;
        if (sceKernelWaitSema(S.free, 1, &patience) < 0) { S.failed = 1; break; }
        /* The GPU reads a slot's indices until its picture is done. */
        if (n >= SLOTS && probe_wait_notify(S.nf, S.start_value + n - SLOTS + 1u, PATIENCE) < 0) { S.failed = 2; break; }
        const uint32_t a = now();
        if (S.look >= 0) group_on_two(&S.slot[n % SLOTS]);
        else group(&S.slot[n % SLOTS]);
        S.group_us[n] = now() - a;
        sceKernelSignalSema(S.ready, 1);
    }
    return 0;
}
static int cores(const char *tag, int three, int check, unsigned count) {
    KzCounts c;
    int rc = 0;
    S.count = count; S.start_value = S.pictures; S.stop = S.failed = 0;
    S.ready = sceKernelCreateSema("kz-ready", 0, 0, SLOTS, NULL);
    S.free = sceKernelCreateSema("kz-free", 0, SLOTS, SLOTS, NULL);
    const SceUID thread = sceKernelCreateThread("kz-group", grouping, sceKernelGetThreadCurrentPriority(), 0x10000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (S.ready < 0 || S.free < 0 || thread < 0) return -5;
    SceUID third = -1;
    S.look = S.looked = -1;
    if (three) {
        S.look = sceKernelCreateSema("kz-look", 0, 0, 1, NULL); S.looked = sceKernelCreateSema("kz-looked", 0, 0, 1, NULL);
        third = sceKernelCreateThread("kz-cull", looking, sceKernelGetThreadCurrentPriority(), 0x10000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (S.look < 0 || S.looked < 0 || third < 0) return -5;
        sceKernelStartThread(third, 0, NULL);
    }
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_0);
    sceKernelStartThread(thread, 0, NULL);
    uint32_t start = 0;
    const uint32_t warm = 4u;
    for (uint32_t n = 0; n < count && !rc; ++n) {
        SceUInt patience = PATIENCE;
        if (sceKernelWaitSema(S.ready, 1, &patience) < 0) give_up("ready");
        if (n == warm) { gpu_done(S.start_value + n, "warm"); start = now(); }
        if (n >= 2u) gpu_done(S.start_value + n - 1u, "ahead"); /* two pictures under way at most */
        const uint32_t a = now();
        rc = issue(&S.slot[n % SLOTS], n & 1u, check, 0, &c);
        S.issue_us[n] = now() - a;
        sceKernelSignalSema(S.free, 1);
    }
    S.stop = 1;
    if (!rc) gpu_done(S.start_value + count, "last");
    const uint32_t us = now() - start;
    sceKernelSignalSema(S.free, 1);
    SceUInt patience = 2u * PATIENCE;
    if (sceKernelWaitThreadEnd(thread, NULL, &patience) < 0) give_up("thread");
    if (three) {
        S.looking = NULL;
        sceKernelSignalSema(S.look, 1);
        patience = PATIENCE;
        if (sceKernelWaitThreadEnd(third, NULL, &patience) < 0) give_up("third thread");
        sceKernelDeleteThread(third); sceKernelDeleteSema(S.look); sceKernelDeleteSema(S.looked);
    }
    sceKernelDeleteThread(thread); sceKernelDeleteSema(S.ready); sceKernelDeleteSema(S.free);
    if (S.failed) give_up(S.failed == 1 ? "free slot" : "slot's picture");
    if (rc) return rc;
    const char *const name = three ? "three_cores" : "two_cores";
    probe_log("M1_%s tag=%s check=%d pictures=%u us_per_picture=%u\n", three ? "THREE_CORES" : "TWO_CORES", tag, check, (unsigned)(count - warm), (unsigned)(us / (count - warm)));
    char what[32];
    snprintf(what, sizeof what, "%s_group", name); timed(tag, what, S.group_us + warm, count - warm);
    if (three) timed(tag, "three_cores_cull", S.cull_us + warm, count - warm);
    snprintf(what, sizeof what, "%s_issue", name); timed(tag, what, S.issue_us + warm, count - warm);
    return 0;
}

/* `once`: only the first picture, for the test over many recordings on a PC. */
static int run(const char *tag, const char *path, uint32_t picture, int once) {
    int rc;
    uint32_t us[7][REPS], crc;
    KzCounts c;
    const unsigned reps = g_gpu.fast_mode ? 3u : 30u;
    Slot *s = &S.slot[0];
    memset(&S, 0, sizeof S);
    probe_log("STEP tag=%s load\n", tag);
    if ((rc = load(path)) != 0) { probe_log("M1_SKIP tag=%s rc=%d\n", tag, rc); if (rc < 0) close_all(); return rc < 0 ? rc : 0; }
    if ((rc = open_all()) != 0) goto done;
    probe_set_game_clocks();
    probe_log_clocks(tag);
    probe_log_memory(tag);

    probe_log("STEP tag=%s group\n", tag);
    group(s);
    if (s->stats.overflow) { rc = -6; goto done; }
    S.fill = 1;
    for (uint32_t i = 0; i < s->stats.groups; ++i) if ((s->pool[s->groups[i].state + 0xd3u] & 0x101u) == 0x101u) S.fill = 0;
    probe_log("M1_CULL tag=%s groups=%u known=%u scanned=%u triangles=%u left_out=%u near=%u\n", tag, (unsigned)s->cull.groups, (unsigned)s->cull.known, (unsigned)s->cull.scanned, (unsigned)s->cull.looked, (unsigned)s->cull.left_out, (unsigned)s->cull.near);
    probe_log("M1_GROUPS tag=%s prims=%u groups=%u indices=%u sprites=%u other=%u bad=%u transfers=%u writes=%u corner_bytes=%u pool_words=%u\n", tag, (unsigned)s->stats.prims,
        (unsigned)s->stats.groups, (unsigned)s->stats.indices, (unsigned)s->stats.sprites, (unsigned)s->stats.other, (unsigned)s->stats.bad_index, (unsigned)s->stats.transfers,
        (unsigned)S.h.writes, (unsigned)s->stats.corner_bytes, (unsigned)s->stats.pool_words);
    probe_log("STEP tag=%s first picture\n", tag);
    uint32_t a = now();
    if ((rc = issue(s, 0, 2, 1, &c)) != 0) goto done;
    a = now() - a;
    counted(tag, "first", &c);
    probe_log("STEP tag=%s first picture on the GPU, cpu_us=%u\n", tag, (unsigned)a);
    uint32_t b = now();
    if (probe_wait_notify(S.nv, S.pictures, PATIENCE) < 0) give_up("first vertices");
    const uint32_t vertices = now() - b;
    gpu_done(S.pictures, "first");
    probe_log("M1_FIRST tag=%s vertices_us=%u gpu_us=%u\n", tag, (unsigned)vertices, (unsigned)(now() - b));
    crc = compare(tag, 0, "first");
    show(0);
    if (g_gpu.dump_pixels) probe_write_pixf_rect(picture, S.picture, KZ_W, KZ_H, KZ_W);
    if (!strcmp(tag, "cost")) { probe_log("STEP tag=%s draw costs\n", tag); draw_costs(tag); }
    if (once) goto done;

    probe_log("M1_UPLOADS tag=%s recorded=%u", tag, (unsigned)S.h.writes);
    probe_log(" left_out=%u\n", (unsigned)settle_uploads());
    probe_log("STEP tag=%s each step alone\n", tag);
    for (int check = 0; check < 3; ++check) {
        static const char *const issue_name[3] = { "issue_trusted", "issue_sixteenth", "issue_all_bytes" }, *const count_name[3] = { "trusted", "sixteenth", "all_bytes" };
        for (unsigned k = 0; k < reps; ++k) {
            W.check = (uint32_t)check; W.rep = k; STEP_AT(1);
            a = now(); memcpy(s->list, S.ram.ptr, S.h.words * 4u); us[0][k] = now() - a;
            s->out.index = S.scratch; s->out.corner = S.corners;
            a = now(); kz_group(s->list, S.h.words, S.ram.ptr, S.h.memory, KZ_RAM_BASE, S.h.address, 1, &s->work, &s->out, &s->stats); us[1][k] = now() - a;
            STEP_AT(2);
            KzCull left = { 0 };
            a = now(); kz_cull(&s->out, &s->stats, S.ram.ptr, S.h.memory, KZ_RAM_BASE, check == 1 ? NULL : S.boxes, &left); us[5][k] = now() - a;
            a = now(); copy_indices(s); us[6][k] = now() - a;
            STEP_AT(3);
            a = now(); rc = issue(s, 1, check, 0, &c); us[2][k] = now() - a;
            STEP_AT(4);
            if (rc) goto done;
            a = now();
            if (probe_wait_notify(S.nv, S.pictures, PATIENCE) < 0) give_up("vertices");
            us[3][k] = now() - a;
            gpu_done(S.pictures, "pixels"); us[4][k] = now() - a;
        }
        if (!check) { timed(tag, "list_copy", us[0], reps); timed(tag, "group", us[1], reps); timed(tag, "gpu_vertices", us[3], reps); timed(tag, "gpu_all", us[4], reps); }
        timed(tag, check == 1 ? "cull_each_triangle" : "cull", us[5], reps);
        if (!check) timed(tag, "copy_indices", us[6], reps);
        timed(tag, issue_name[check], us[2], reps);
        if ((rc = issue(s, 1, check, 1, &c)) != 0) goto done;
        gpu_done(S.pictures, "counted");
        counted(tag, count_name[check], &c);
    }
    const uint32_t again = compare(tag, 1, "repeated");
    if (g_gpu.dump_pixels && again != crc) probe_write_pixf_rect(picture + 2u, S.picture, KZ_W, KZ_H, KZ_W);
    if (again != crc) probe_log("M1_NOTE tag=%s the repeated picture differs from the first\n", tag);

    /* Reading the list alone: no draw is into this target. */
    for (unsigned k = 0; k < reps; ++k) { a = now(); kz_group(s->list, S.h.words, S.ram.ptr, S.h.memory, KZ_RAM_BASE, 0x1ffff0u, 1, &s->work, &s->out, &s->stats); us[0][k] = now() - a; }
    timed(tag, "group_only_read", us[0], reps);

    probe_log("STEP tag=%s two cores\n", tag);
    if ((rc = cores(tag, 0, 1, g_gpu.fast_mode ? 6u : 100u)) != 0) goto done;
    if (compare(tag, 1, "two_cores") != crc) probe_log("M1_NOTE tag=%s the two cores' picture differs from the first\n", tag);
    probe_log("STEP tag=%s three cores\n", tag);
    if ((rc = cores(tag, 1, 1, g_gpu.fast_mode ? 6u : 100u)) != 0) goto done;
    if (compare(tag, 1, "three_cores") != crc) probe_log("M1_NOTE tag=%s the three cores' picture differs from the first\n", tag);
done:
    if (rc) probe_log("M1_FAIL tag=%s rc=%08x\n", tag, (unsigned)rc);
    probe_log("STEP tag=%s close\n", tag);
    close_all();
    return rc;
}

/* kzodg0001_c00.kzm and on, as many as there are. */
static int run_all(int rc, char kind, uint32_t picture) {
    for (uint32_t i = 0; i < 100u; ++i) {
        char path[40], tag[8];
        snprintf(path, sizeof path, "ux0:data/kzodg0001_%c%02u.kzm", kind, (unsigned)i); snprintf(tag, sizeof tag, "%c%02u", kind, (unsigned)i);
        const SceUID there = sceIoOpen(path, SCE_O_RDONLY, 0);
        if (there < 0) break;
        sceIoClose(there);
#ifdef FOR_VITA3K_BUILD
        const int one = run(tag, path, picture + i, 1);
#else
        const int one = run(tag, path, picture + i, 0);
#endif
        if (!rc) rc = one;
    }
    return rc;
}

int main(void) {
    probe_log_init();
    probe_log_thread();
    probe_set_game_clocks();
    int rc = probe_gpu_init(), clean;
    probe_log("INIT rc=%d\n", rc);
    if (!rc) {
        probe_present_clear(0xff203040u);
        const SceUID watch = sceKernelCreateThread("kz-watch", watching, sceKernelGetThreadCurrentPriority() - 1, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (watch >= 0) sceKernelStartThread(watch, 0, NULL);
        rc = run("gow", "ux0:data/kzodg0001_gow.kzm", 40u, 0);
        const int race = run("race", "ux0:data/kzodg0001_nfs.kzm", 41u, 0);
        if (!rc) rc = race;
        rc = run_all(rc, 'c', 100u);
        const int cost = run("cost", "ux0:data/kzodg0001_nfs.kzm", 42u, 1);
        if (!rc) rc = cost;
        /* What once stopped the app comes last. */
        rc = run_all(rc, 'z', 200u);
        /* Last of all: it may get stuck, and then nothing after it runs. */
        const int hunt = run_hang_hunt("ux0:data/kzodg0001_hunt.gep");
        if (hunt == 1) { probe_log("DONE rc=%d cleanup=0 stuck=1\n", rc); probe_log_flush(); sceKernelExitProcess(1); }
        if (!rc) rc = hunt;
    }
    probe_log("STOP rc=%d\n", rc);
    clean = probe_gpu_shutdown();
    probe_log("DONE rc=%d cleanup=%d\n", rc, clean);
    probe_log_flush(); sceKernelExitProcess(rc || clean ? 1 : 0);
    return 0;
}
