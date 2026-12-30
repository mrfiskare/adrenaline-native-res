/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Common GXM setup, memory helpers, logging, and safe waits for kzodg_probe. */
#include "probe_common.h"
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Check main memory budget at build time (Vita3K does not enforce it). */
#define PROBE_P3_ARENA_MAX   (16u * PROBE_MIB)
#define PROBE_P3_BUFFER_MAX  (32u * PROBE_MIB)
#define PROBE_P3_TEX_MAX     (8u * PROBE_MIB)
#define PROBE_P3_READBACK    (4u * PROBE_MIB)
#define PROBE_OTHER_MAX      (16u * PROBE_MIB)
_Static_assert(
    PROBE_HEAP_BYTES + PROBE_PARAM_BYTES + PROBE_VDM_RING + PROBE_VERTEX_RING +
    PROBE_FRAG_RING + PROBE_FUSSE_RING + PROBE_PATCH_BUF + PROBE_PATCH_VUSSE +
    PROBE_PATCH_FUSSE + PROBE_P3_ARENA_MAX + PROBE_P3_BUFFER_MAX +
    PROBE_P3_TEX_MAX + PROBE_P3_READBACK + PROBE_OTHER_MAX <= PROBE_USER_BUDGET,
    "kzodg_probe exceeds 240 MiB console user memory budget"
);

unsigned int _newlib_heap_size_user = PROBE_HEAP_BYTES;

ProbeGpu g_gpu;

static ProbeBlock g_sys_blocks[16];
static unsigned g_sys_nblocks;
static int g_display_rc;
static SceGxmContextParams g_ctx_params;

void probe_log_init(void) {
    sceIoMkdir("ux0:data", 0777);
    SceUID fd = sceIoOpen(PROBE_LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd >= 0) {
        sceIoWrite(fd, "START\n", 6);
        sceIoClose(fd);
    }
    sceIoRemove(PROBE_PIXELS_PATH);
}

volatile uint32_t probe_log_retries;
static int log_write(const char *p, uint32_t n) {
    SceUID fd = -1;
    /* Someone may be reading the log over the network just now. */
    for (int k = 0; k < 100 && (fd = sceIoOpen(PROBE_LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666)) < 0; ++k) { ++probe_log_retries; sceKernelDelayThread(10000); }
    if (fd < 0) return 0;
    const int done = sceIoWrite(fd, p, (SceSize)n);
    return sceIoClose(fd) >= 0 && done == (int)n;
}
/* With probe_log_thread() a thread of its own writes the log, so a file that blocks stops nobody else. */
static struct { char text[128 * 1024]; volatile uint32_t end, written; SceUID thread, lock, more; } L = { .thread = -1 };
static int log_thread(SceSize bytes, void *data) {
    (void)bytes; (void)data;
    for (;;) {
        sceKernelWaitSema(L.more, 1, NULL);
        while (L.written != L.end) {
            const uint32_t end = L.end;
            if (log_write(L.text + L.written, end - L.written)) L.written = end; else sceKernelDelayThread(100000);
        }
    }
    return 0;
}
void probe_log_thread(void) {
    L.lock = sceKernelCreateSema("kz-log-lock", 0, 1, 1, NULL);
    L.more = sceKernelCreateSema("kz-log-more", 0, 0, 0x7fff, NULL);
    const SceUID thread = sceKernelCreateThread("kz-log", log_thread, sceKernelGetThreadCurrentPriority() - 2, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (L.lock < 0 || L.more < 0 || thread < 0 || sceKernelStartThread(thread, 0, NULL) < 0) return;
    L.thread = thread;
}
/* Before the end: waits for what is still to be written, but not for ever. */
void probe_log_flush(void) {
    for (int k = 0; L.thread >= 0 && L.written != L.end && k < 300; ++k) sceKernelDelayThread(10000);
}
void probe_log(const char *fmt, ...) {
    char buf[768];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n <= 0) return;
    if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
    if (L.thread < 0) { log_write(buf, (uint32_t)n); return; }
    sceKernelWaitSema(L.lock, 1, NULL);
    if (L.end + (uint32_t)n <= sizeof L.text) { memcpy(L.text + L.end, buf, (size_t)n); L.end += (uint32_t)n; }
    sceKernelSignalSema(L.lock, 1);
    sceKernelSignalSema(L.more, 1);
}

void probe_set_clocks(int cpu, int gpu, int bus, int xbar) {
    scePowerSetArmClockFrequency(cpu);
    scePowerSetBusClockFrequency(bus);
    scePowerSetGpuClockFrequency(gpu);
    scePowerSetGpuXbarClockFrequency(xbar);
}

void probe_set_game_clocks(void) {
    /* Stock Adrenaline clocks measured in both GoW and NFS by kzodg_probe_plugin. */
    probe_set_clocks(333, 222, 222, 111);
}

void probe_set_max_clocks(void) {
    probe_set_clocks(444, 222, 222, 166);
}

void probe_log_clocks(const char *tag) {
    probe_log("CLOCKS tag=%s cpu=%d gpu=%d bus=%d xbar=%d\n",
              tag,
              scePowerGetArmClockFrequency(),
              scePowerGetGpuClockFrequency(),
              scePowerGetBusClockFrequency(),
              scePowerGetGpuXbarClockFrequency());
}

void probe_log_memory(const char *tag) {
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    int rc = sceKernelGetFreeMemorySize(&info);
    probe_log("MEMORY tag=%s rc=%d free_user=%d(%dK) free_cdram=%d(%dK) free_phycont=%d(%dK)\n",
              tag, rc,
              info.size_user, info.size_user / 1024,
              info.size_cdram, info.size_cdram / 1024,
              info.size_phycont, info.size_phycont / 1024);
}

int probe_alloc_block(const char *name, uint32_t bytes, int kind, ProbeBlock *out, uint32_t *usse_offset) {
    memset(out, 0, sizeof(*out));
    out->id = -1;
    out->kind = -1;
    uint32_t align = kind >= PROBE_MEM_CDRAM_UNMAP ? (256u * 1024u) : 4096u;
    bytes = (bytes + align - 1u) & ~(align - 1u);
    SceKernelMemBlockType mtype = kind >= PROBE_MEM_CDRAM_UNMAP
        ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW
        : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    SceUID id = sceKernelAllocMemBlock(name, mtype, bytes, NULL);
    if (id < 0) {
        probe_log("ALLOC_FAIL name=%s bytes=%u kind=%d rc=%08x\n", name, (unsigned)bytes, kind, (unsigned)id);
        probe_log_memory("alloc_fail");
        return id;
    }
    void *ptr = NULL;
    int rc = sceKernelGetMemBlockBase(id, &ptr);
    if (rc < 0) {
        probe_log("BASE_FAIL name=%s bytes=%u kind=%d rc=%08x\n", name, (unsigned)bytes, kind, (unsigned)rc);
        sceKernelFreeMemBlock(id);
        return rc;
    }
    memset(ptr, 0, bytes);
    if (kind == PROBE_MEM_MAIN_RW || kind == PROBE_MEM_CDRAM_RW)
        rc = sceGxmMapMemory(ptr, bytes, SCE_GXM_MEMORY_ATTRIB_RW);
    else if (kind == PROBE_MEM_MAIN_VUSSE)
        rc = sceGxmMapVertexUsseMemory(ptr, bytes, usse_offset);
    else if (kind == PROBE_MEM_MAIN_FUSSE)
        rc = sceGxmMapFragmentUsseMemory(ptr, bytes, usse_offset);
    if (rc < 0) {
        probe_log("MAP_FAIL name=%s bytes=%u kind=%d rc=%08x\n", name, (unsigned)bytes, kind, (unsigned)rc);
        sceKernelFreeMemBlock(id);
        return rc;
    }
    out->id = id;
    out->ptr = ptr;
    out->bytes = bytes;
    out->kind = kind;
    return 0;
}

void probe_free_block(ProbeBlock *blk) {
    if (!blk || blk->id < 0) return;
    if (blk->kind == PROBE_MEM_MAIN_FUSSE) sceGxmUnmapFragmentUsseMemory(blk->ptr);
    else if (blk->kind == PROBE_MEM_MAIN_VUSSE) sceGxmUnmapVertexUsseMemory(blk->ptr);
    else if (blk->kind == PROBE_MEM_MAIN_RW || blk->kind == PROBE_MEM_CDRAM_RW) sceGxmUnmapMemory(blk->ptr);
    sceKernelFreeMemBlock(blk->id);
    blk->id = -1;
    blk->ptr = NULL;
    blk->bytes = 0;
    blk->kind = -1;
}

static void *sys_alloc(const char *name, uint32_t bytes, int kind, uint32_t *usse_offset) {
    if (g_sys_nblocks >= sizeof(g_sys_blocks) / sizeof(g_sys_blocks[0])) return NULL;
    ProbeBlock *b = &g_sys_blocks[g_sys_nblocks];
    if (probe_alloc_block(name, bytes, kind, b, usse_offset) < 0) return NULL;
    g_sys_nblocks++;
    return b->ptr;
}

static void *patch_alloc(void *user, unsigned size) { (void)user; return malloc(size); }
static void patch_free(void *user, void *mem) { (void)user; free(mem); }

static void display_queue_cb(const void *data) {
    SceDisplayFrameBuf fb;
    memset(&fb, 0, sizeof(fb));
    fb.size = sizeof(fb);
    fb.base = *(void *const *)data;
    fb.pitch = 960;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = 960;
    fb.height = 544;
    g_display_rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (!g_display_rc) g_display_rc = sceDisplayWaitVblankStart();
}

int probe_gpu_init(void) {
    memset(&g_gpu, 0, sizeof(g_gpu));
    g_gpu.fast_mode = probe_file_exists(PROBE_FAST_FLAG);
    g_gpu.dump_pixels = probe_file_exists(PROBE_DUMP_FLAG);
#ifdef FOR_VITA3K_BUILD
    g_gpu.is_vita3k_build = 1;
#endif
    probe_log("FLAGS fast=%d dump_pixels=%d vita3k_build=%d\n",
              g_gpu.fast_mode, g_gpu.dump_pixels, g_gpu.is_vita3k_build);
    probe_log_memory("at_start");

    SceGxmInitializeParams g;
    memset(&g, 0, sizeof(g));
    g.displayQueueMaxPendingCount = 2;
    g.displayQueueCallback = display_queue_cb;
    g.displayQueueCallbackDataSize = sizeof(void *);
    g.parameterBufferSize = PROBE_PARAM_BYTES;
    int rc = sceGxmInitialize(&g);
    if (rc) {
        probe_log("GXM_INIT_FAIL rc=%08x\n", (unsigned)rc);
        return rc;
    }
    g_gpu.initialized = 1;

    SceGxmContextParams c;
    memset(&c, 0, sizeof(c));
    c.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    c.vdmRingBufferMemSize = PROBE_VDM_RING;
    c.vertexRingBufferMemSize = PROBE_VERTEX_RING;
    c.fragmentRingBufferMemSize = PROBE_FRAG_RING;
    c.fragmentUsseRingBufferMemSize = PROBE_FUSSE_RING;
    c.hostMem = sys_alloc("kz-host", c.hostMemSize, PROBE_MEM_MAIN_UNMAP, NULL);
    c.vdmRingBufferMem = sys_alloc("kz-vdm", c.vdmRingBufferMemSize, PROBE_MEM_MAIN_RW, NULL);
    c.vertexRingBufferMem = sys_alloc("kz-vertex", c.vertexRingBufferMemSize, PROBE_MEM_MAIN_RW, NULL);
    c.fragmentRingBufferMem = sys_alloc("kz-frag", c.fragmentRingBufferMemSize, PROBE_MEM_MAIN_RW, NULL);
    c.fragmentUsseRingBufferMem = sys_alloc("kz-fusse-ring", c.fragmentUsseRingBufferMemSize, PROBE_MEM_MAIN_FUSSE, &c.fragmentUsseRingBufferOffset);
    if (!c.hostMem || !c.vdmRingBufferMem || !c.vertexRingBufferMem || !c.fragmentRingBufferMem || !c.fragmentUsseRingBufferMem) {
        probe_log("GXM_CTX_ALLOC_FAIL\n");
        return -10;
    }
    g_ctx_params = c;
    rc = sceGxmCreateContext(&g_ctx_params, &g_gpu.ctx);
    if (rc) {
        probe_log("GXM_CTX_FAIL rc=%08x\n", (unsigned)rc);
        return rc;
    }

    for (unsigned i = 0; i < 2; ++i) {
        rc = sceGxmSyncObjectCreate(&g_gpu.display_sync[i]);
        if (rc) {
            probe_log("GXM_SYNC_FAIL i=%u rc=%08x\n", i, (unsigned)rc);
            return rc;
        }
        g_gpu.display[i] = (uint32_t *)sys_alloc("kz-display", 960u * 544u * 4u, PROBE_MEM_CDRAM_UNMAP, NULL);
        if (!g_gpu.display[i]) return -11;
    }

    SceGxmShaderPatcherParams pp;
    memset(&pp, 0, sizeof(pp));
    pp.hostAllocCallback = patch_alloc;
    pp.hostFreeCallback = patch_free;
    pp.bufferMemSize = PROBE_PATCH_BUF;
    pp.vertexUsseMemSize = PROBE_PATCH_VUSSE;
    pp.fragmentUsseMemSize = PROBE_PATCH_FUSSE;
    pp.bufferMem = sys_alloc("kz-patch", pp.bufferMemSize, PROBE_MEM_MAIN_RW, NULL);
    pp.vertexUsseMem = sys_alloc("kz-vusse", pp.vertexUsseMemSize, PROBE_MEM_MAIN_VUSSE, &pp.vertexUsseOffset);
    pp.fragmentUsseMem = sys_alloc("kz-fusse", pp.fragmentUsseMemSize, PROBE_MEM_MAIN_FUSSE, &pp.fragmentUsseOffset);
    if (!pp.bufferMem || !pp.vertexUsseMem || !pp.fragmentUsseMem) {
        probe_log("GXM_PATCH_ALLOC_FAIL\n");
        return -12;
    }
    rc = sceGxmShaderPatcherCreate(&pp, &g_gpu.patch);
    if (rc) {
        probe_log("GXM_PATCH_FAIL rc=%08x\n", (unsigned)rc);
        return rc;
    }

    probe_log_memory("after_gxm_init");
    return 0;
}

int probe_gpu_reset_context(void) {
    if (!g_gpu.initialized || !g_ctx_params.hostMem) return -1;
    if (g_gpu.ctx) {
        sceGxmFinish(g_gpu.ctx);
        int rc = sceGxmDestroyContext(g_gpu.ctx);
        g_gpu.ctx = NULL;
        if (rc < 0) {
            probe_log("CTX_RESET_DESTROY_FAIL rc=%08x\n", (unsigned)rc);
            return rc;
        }
    }
    memset(g_ctx_params.hostMem, 0, g_ctx_params.hostMemSize);
    int rc = sceGxmCreateContext(&g_ctx_params, &g_gpu.ctx);
    if (rc < 0) {
        probe_log("CTX_RESET_CREATE_FAIL rc=%08x\n", (unsigned)rc);
        return rc;
    }
    return 0;
}

int probe_present_clear(uint32_t argb) {
    if (!g_gpu.display[g_gpu.back]) return -1;
    uint32_t *dst = g_gpu.display[g_gpu.back];
    for (unsigned i = 0; i < 960u * 544u; ++i) dst[i] = argb;
    int rc = sceGxmDisplayQueueAddEntry(g_gpu.display_sync[g_gpu.back ^ 1u],
                                        g_gpu.display_sync[g_gpu.back],
                                        &g_gpu.display[g_gpu.back]);
    if (rc) return rc;
    g_gpu.displayed = 1;
    rc = sceGxmDisplayQueueFinish();
    if (rc) return rc;
    g_gpu.back ^= 1u;
    return g_display_rc;
}

int probe_gpu_shutdown(void) {
    int rc = 0;
    if (g_gpu.initialized) {
        int e = sceGxmDisplayQueueFinish();
        if (e && !rc) rc = e;
    }
    if (g_gpu.display[0]) {
        int e = sceDisplaySetFrameBuf(NULL, SCE_DISPLAY_SETBUF_NEXTFRAME);
        if (e && !rc) rc = e;
        e = sceDisplayWaitVblankStart();
        if (e && !rc) rc = e;
    }
    probe_log("CLEAN context\n");
    if (g_gpu.ctx) {
        sceGxmFinish(g_gpu.ctx);
        int e = sceGxmDestroyContext(g_gpu.ctx);
        if (e && !rc) rc = e;
        g_gpu.ctx = NULL;
    }
    probe_log("CLEAN patcher\n");
    if (g_gpu.patch) {
        int e = sceGxmShaderPatcherDestroy(g_gpu.patch);
        if (e && !rc) rc = e;
        g_gpu.patch = NULL;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (g_gpu.display_sync[i]) {
            int e = sceGxmSyncObjectDestroy(g_gpu.display_sync[i]);
            if (e && !rc) rc = e;
            g_gpu.display_sync[i] = NULL;
        }
    }
    probe_log("CLEAN memory\n");
    while (g_sys_nblocks > 0) {
        ProbeBlock *b = &g_sys_blocks[--g_sys_nblocks];
        /* Vita3K/SceDisplay can retain the last scanout buffer until exit. */
        if (g_gpu.displayed && b->kind == PROBE_MEM_CDRAM_UNMAP) continue;
        probe_free_block(b);
    }
    probe_log("CLEAN terminate\n");
    if (g_gpu.initialized) {
        int e = sceGxmTerminate();
        if (e && !rc) rc = e;
        g_gpu.initialized = 0;
    }
    return rc;
}

int probe_wait_notify(volatile uint32_t *slot, uint32_t target, uint32_t timeout_us) {
    uint64_t start = sceKernelGetProcessTimeWide();
    while (!probe_seq_reached(*slot, target)) {
        if ((uint32_t)(sceKernelGetProcessTimeWide() - start) >= timeout_us) return -60;
        sceKernelDelayThread(10);
    }
    return 0;
}

int probe_file_exists(const char *path) {
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

int probe_write_pixf(uint32_t index, const uint32_t *rgbx, uint32_t width, uint32_t height, uint32_t stride) {
    if (width != 480 || height != 272) return -1;
    uint32_t header[4] = { 0x46584950u, index, height, 0u }; /* "PIXF" */
    SceUID fd = sceIoOpen(PROBE_PIXELS_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (fd < 0) return fd;
    int rc = 0;
    if (sceIoWrite(fd, header, sizeof(header)) != (int)sizeof(header)) rc = -2;
    uint32_t line[480];
    for (uint32_t y = 0; y < height && !rc; ++y) {
        const uint32_t *src = rgbx + y * stride;
        for (uint32_t x = 0; x < width; ++x) line[x] = src[x] | 0xff000000u;
        if (sceIoWrite(fd, line, sizeof(line)) != (int)sizeof(line)) rc = -3;
    }
    sceIoClose(fd);
    return rc;
}

int probe_write_pixf_rect(uint32_t index, const uint32_t *rgbx, uint32_t width, uint32_t height, uint32_t stride) {
    if (!rgbx || !width || !height || width > 960u || height > 544u || stride < width) return -1;
    uint32_t header[4] = { 0x46584950u, index, height, width }; /* "PIXF" with explicit width */
    SceUID fd = sceIoOpen(PROBE_PIXELS_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (fd < 0) return fd;
    int rc = 0;
    if (sceIoWrite(fd, header, sizeof(header)) != (int)sizeof(header)) rc = -2;
    uint32_t line[960];
    uint32_t row_bytes = width * 4u;
    for (uint32_t y = 0; y < height && !rc; ++y) {
        const uint32_t *src = rgbx + y * stride;
        for (uint32_t x = 0; x < width; ++x) line[x] = src[x] | 0xff000000u;
        if (sceIoWrite(fd, line, row_bytes) != (int)row_bytes) rc = -3;
    }
    sceIoClose(fd);
    return rc;
}

void probe_make_ortho(float m[16], float width, float height) {
    memset(m, 0, 16 * sizeof(float));
    /* Row-major / GXM mul(float4, wvp) convention matching nativeres_color_v.cg */
    m[0] = 2.0f / width;
    m[5] = -2.0f / height;
    m[10] = 1.0f;
    m[12] = -1.0f;
    m[13] = 1.0f;
    m[15] = 1.0f;
}
