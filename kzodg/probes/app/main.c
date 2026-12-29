/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kzodg_probe (M0.6): GoW 11953 shader micro-probe + CPU stage benchmark. */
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

    int rc_gpu = run_probe_m06_gpu();
    int rc_cpu = run_probe_m06_cpu();

    probe_log("PROBE_SUMMARY rc_gpu=%d rc_cpu=%d\n", rc_gpu, rc_cpu);
    if (rc_gpu || rc_cpu) rc = rc_gpu ? rc_gpu : rc_cpu;

done:
    probe_log("STOP rc=%d\n", rc);
    probe_swap_shutdown();
    int cleanup = probe_gpu_shutdown();
    probe_log("DONE rc=%d cleanup=%d\n", rc, cleanup);
    sceKernelExitProcess((rc || cleanup) ? 1 : 0);
    return (rc || cleanup) ? 1 : 0;
}
