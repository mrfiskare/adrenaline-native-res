/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kzodg_probe (M0.7): GoW 11953 shader micro-probe + CPU stage benchmark. */
#include "probe_common.h"
#include "probe_swap.h"
#include <psp2/kernel/processmgr.h>

int main(void) {
    probe_log_init();
    probe_set_game_clocks(); /* 333/222/222/111 matching GoW */
    probe_log_clocks("startup");

    int rc = probe_gpu_init();
    probe_log("INIT rc=%d\n", rc);
    if (rc) goto done;

    rc = probe_swap_init(g_gpu.patch);
    if (rc) {
        probe_log("SWAP_INIT err=%d\n", rc);
        goto done;
    }

    /* Show a clean frame so the screen isn't blank while running. */
    probe_present_clear(0xff203040u);

    int rc_gpu = 0, rc_cpu = 0;
#ifndef PROBE_ONLY_PIPE /* for a quick look in Vita3K */
    rc_gpu = run_probe_m06_gpu();
#ifndef PROBE_ONLY_PREPARE
    rc_cpu = run_probe_m06_cpu();
#endif
#endif
#ifdef PROBE_ONLY_PREPARE /* recordings for kzodg/renderer, on a PC */
    rc = rc_gpu;
    goto done;
#endif
    int rc_gow = run_probe_m07_pipe("gow", PROBE_GEP_PATH, 20u);
    int rc_nfs = run_probe_m07_pipe("nfs", PROBE_NFS_GEP_PATH, 30u);

    probe_log("PROBE_SUMMARY rc_gpu=%d rc_cpu=%d rc_pipe_gow=%d rc_pipe_nfs=%d\n", rc_gpu, rc_cpu, rc_gow, rc_nfs);
    rc = rc_gpu ? rc_gpu : rc_cpu ? rc_cpu : rc_gow ? rc_gow : rc_nfs;

done:
    probe_log("STOP rc=%d\n", rc);
    probe_swap_shutdown();
    int cleanup = probe_gpu_shutdown();
    probe_log("DONE rc=%d cleanup=%d\n", rc, cleanup);
    sceKernelExitProcess((rc || cleanup) ? 1 : 0);
    return (rc || cleanup) ? 1 : 0;
}
