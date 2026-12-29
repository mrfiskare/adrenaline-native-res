/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kzodg_probe_plugin (M0 Probe 1):
 * Read-only Vita user plugin that loads next to Adrenaline, hooks nothing,
 * allocates no memory blocks, and creates no GPU mappings.
 *
 * Every ~2 seconds it appends to ux0:data/kzodg_probe_plugin.log:
 *   - sceKernelGetFreeMemorySize (user, CDRAM, phycont) + running minimums
 *   - CPU, GPU (instant + peak across 4 active-frame polls), bus, xbar clocks
 *   - sceKernelGetMemBlockInfoByAddr for PSP RAM blocks (never 0x04200000..0x047fffff)
 *   - current display framebuffer metadata (read-only, no pixel reads)
 */
#include "format.h"
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <stdint.h>

#define LOG_DIR  "ux0:data"
#define LOG_PATH "ux0:data/kzodg_probe_plugin.log"
#define SAMPLE_PERIOD_US 2000000u
#define CLOCK_POLLS 4
#define CLOCK_POLL_GAP_US 8000u

/* Safe Vita addresses for Adrenaline's PSP RAM blocks and Sony framebuffer.
 * PSP 0x04200000..0x047fffff (Vita 0x6c200000..0x6c7fffff) is strictly off limits. */
static const struct {
    uint32_t addr;
    const char *label;
} k_probe_addrs[KZODG_BLOCK_PROBES] = {
    { 0x70000000u, "psp_ram_08000000" },
    { 0x72000000u, "psp_ram_0a000000" },
    { 0x73000000u, "psp_ext_0b000000" },
    { 0x74000000u, "pspemu_fb_74000000" },
};

static char g_buf[2048];
static KzodgTracker g_tracker;

static void write_log(const char *text, int len, int truncate) {
    if (len <= 0) return;
    int flags = SCE_O_WRONLY | SCE_O_CREAT | (truncate ? SCE_O_TRUNC : SCE_O_APPEND);
    SceUID fd = sceIoOpen(LOG_PATH, flags, 0666);
    if (fd < 0) return;
    sceIoWrite(fd, text, (SceSize)len);
    sceIoClose(fd);
}

static void probe_blocks(KzodgBlockSnapshot out[KZODG_BLOCK_PROBES]) {
    for (unsigned i = 0; i < KZODG_BLOCK_PROBES; ++i) {
        out[i].query_addr = k_probe_addrs[i].addr;
        out[i].label = k_probe_addrs[i].label;
        out[i].rc = -1;
        out[i].mapped_base = 0;
        out[i].mapped_size = 0;
        out[i].memory_type = 0;
        out[i].access = 0;
        out[i].block_type = 0;
        if (!kzodg_addr_is_safe_to_query(out[i].query_addr)) continue;
        SceKernelMemBlockInfo info;
        sceClibMemset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        int rc = sceKernelGetMemBlockInfoByAddr((void *)(uintptr_t)out[i].query_addr, &info);
        out[i].rc = rc;
        if (rc >= 0) {
            out[i].mapped_base = (uint32_t)(uintptr_t)info.mappedBase;
            out[i].mapped_size = info.mappedSize;
            out[i].memory_type = info.memoryType;
            out[i].access = info.access;
            out[i].block_type = info.type;
        }
    }
}

static void sample_once(uint32_t seq, uint64_t start_us) {
    KzodgSample s;
    sceClibMemset(&s, 0, sizeof(s));
    s.seq = seq;

    /* Align to vblank so we sample clocks during active frame submission. */
    sceDisplayWaitVblankStart();
    s.uptime_ms = (uint32_t)((sceKernelGetProcessTimeWide() - start_us) / 1000ull);

    SceKernelFreeMemorySizeInfo mem;
    sceClibMemset(&mem, 0, sizeof(mem));
    mem.size = sizeof(mem);
    s.mem_rc = sceKernelGetFreeMemorySize(&mem);
    if (s.mem_rc >= 0) {
        s.free_user = mem.size_user;
        s.free_cdram = mem.size_cdram;
        s.free_phycont = mem.size_phycont;
    }

    s.cpu_mhz = scePowerGetArmClockFrequency();
    s.gpu_mhz = scePowerGetGpuClockFrequency();
    s.gpu_peak_mhz = s.gpu_mhz;
    s.bus_mhz = scePowerGetBusClockFrequency();
    s.xbar_mhz = scePowerGetGpuXbarClockFrequency();

    /* Poll clocks across ~24 ms so we observe the active GPU frequency even if
     * the first read landed in a brief idle gap. Read-only queries only. */
    for (int i = 1; i < CLOCK_POLLS; ++i) {
        sceKernelDelayThread(CLOCK_POLL_GAP_US);
        int g = scePowerGetGpuClockFrequency();
        if (g > s.gpu_peak_mhz) s.gpu_peak_mhz = g;
        int c = scePowerGetArmClockFrequency();
        if (c > s.cpu_mhz) s.cpu_mhz = c;
    }

    SceDisplayFrameBuf fb;
    sceClibMemset(&fb, 0, sizeof(fb));
    fb.size = sizeof(fb);
    s.fb_rc = sceDisplayGetFrameBuf(&fb, SCE_DISPLAY_SETBUF_IMMEDIATE);
    if (s.fb_rc >= 0) {
        s.fb_base = (uint32_t)(uintptr_t)fb.base;
        s.fb_w = fb.width;
        s.fb_h = fb.height;
        s.fb_pitch = fb.pitch;
        s.fb_fmt = fb.pixelformat;
    }

    unsigned min_changed = kzodg_tracker_update_mem(&g_tracker, &s);

    KzodgBlockSnapshot blocks[KZODG_BLOCK_PROBES];
    probe_blocks(blocks);

    int pos = 0;
    pos += sceClibSnprintf(
        g_buf + pos, (int)sizeof(g_buf) - pos,
        "SAMPLE seq=%u t_ms=%u mem_rc=%d free_user=%d(%dK) free_cdram=%d(%dK) free_phycont=%d(%dK) "
        "cpu=%d gpu=%d gpu_peak=%d bus=%d xbar=%d fb_rc=%d fb=%ux%u@%u fmt=%u base=%08x\n",
        (unsigned)s.seq, (unsigned)s.uptime_ms, (int)s.mem_rc,
        (int)s.free_user, (int)(s.free_user / 1024),
        (int)s.free_cdram, (int)(s.free_cdram / 1024),
        (int)s.free_phycont, (int)(s.free_phycont / 1024),
        (int)s.cpu_mhz, (int)s.gpu_mhz, (int)s.gpu_peak_mhz,
        (int)s.bus_mhz, (int)s.xbar_mhz,
        (int)s.fb_rc, (unsigned)s.fb_w, (unsigned)s.fb_h,
        (unsigned)s.fb_pitch, (unsigned)s.fb_fmt, (unsigned)s.fb_base);

    if (min_changed || (seq % 10u) == 0u) {
        pos += sceClibSnprintf(
            g_buf + pos, (int)sizeof(g_buf) - pos,
            "MIN seq=%u t_ms=%u min_user=%d(%dK) min_cdram=%d(%dK) min_phycont=%d(%dK) max_gpu=%d\n",
            (unsigned)s.seq, (unsigned)s.uptime_ms,
            (int)g_tracker.min_user, (int)(g_tracker.min_user / 1024),
            (int)g_tracker.min_cdram, (int)(g_tracker.min_cdram / 1024),
            (int)g_tracker.min_phycont, (int)(g_tracker.min_phycont / 1024),
            (int)g_tracker.max_gpu_mhz);
    }

    for (unsigned i = 0; i < KZODG_BLOCK_PROBES; ++i) {
        if (!g_tracker.blocks_valid || kzodg_block_changed(&g_tracker.last_blocks[i], &blocks[i])) {
            pos += sceClibSnprintf(
                g_buf + pos, (int)sizeof(g_buf) - pos,
                "BLOCK seq=%u t_ms=%u name=%s query=%08x rc=%08x base=%08x size=%u(%uK) memtype=%d access=%08x btype=%08x\n",
                (unsigned)s.seq, (unsigned)s.uptime_ms, blocks[i].label,
                (unsigned)blocks[i].query_addr, (unsigned)blocks[i].rc,
                (unsigned)blocks[i].mapped_base, (unsigned)blocks[i].mapped_size,
                (unsigned)(blocks[i].mapped_size / 1024u),
                (int)blocks[i].memory_type, (unsigned)blocks[i].access,
                (unsigned)blocks[i].block_type);
            g_tracker.last_blocks[i] = blocks[i];
        }
    }
    g_tracker.blocks_valid = 1;

    if (pos > (int)sizeof(g_buf) - 1) pos = (int)sizeof(g_buf) - 1;
    write_log(g_buf, pos, 0);
}

static int probe_thread(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    sceIoMkdir(LOG_DIR, 0777);
    kzodg_tracker_init(&g_tracker);
    uint64_t start_us = sceKernelGetProcessTimeWide();

    int n = sceClibSnprintf(
        g_buf, (int)sizeof(g_buf),
        "KZODG_PROBE_PLUGIN v1 mode=readonly_nohooks_noalloc_nogpumap\n");
    write_log(g_buf, n, 1);

    /* Sample at startup, +500 ms, then every 2 seconds. */
    uint32_t seq = 0;
    sample_once(seq++, start_us);
    sceKernelDelayThread(500000u);
    sample_once(seq++, start_us);
    for (;;) {
        sceKernelDelayThread(SAMPLE_PERIOD_US);
        sample_once(seq++, start_us);
    }
    return 0;
}

void _start() __attribute__((weak, alias("module_start")));
int module_start(SceSize args, const void *argp) {
    (void)args;
    (void)argp;
    SceUID th = sceKernelCreateThread("KzodgProbePlugin", probe_thread, 0x60, 0x2000, 0, 0, NULL);
    if (th >= 0) sceKernelStartThread(th, 0, NULL);
    return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, const void *argp) {
    (void)args;
    (void)argp;
    return SCE_KERNEL_STOP_CANCEL; /* thread runs until Adrenaline closes */
}
