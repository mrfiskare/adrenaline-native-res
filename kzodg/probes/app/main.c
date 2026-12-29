/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kzodg_probe (M0 Probes 2, 3, and 5): standalone GXM measurement app. */
#include "probe_common.h"
#include <psp2/kernel/processmgr.h>

int main(void) {
    probe_log_init();
    probe_set_game_clocks();
    probe_log_clocks("startup");

    int rc = probe_gpu_init();
    probe_log("INIT rc=%d\n", rc);
    if (rc) goto done;

    /* Show a clean frame so the screen isn't blank while running. */
    probe_present_clear(0xff203040u);

    /* Run Probe 3 first in a fresh process with a clean SceGxmContext, then
     * run the minimal __nativecolor read+writeback isolation test. Full Probe 2
     * (34 configs) and Probe 5 (0B/0C finished; 5E left out) are skipped. */
    int rc3 = run_probe3();
    int rcfb = run_probe2_min_fbread();

    probe_log("PROBE_SUMMARY rc3=%d rcfb=%d\n", rc3, rcfb);
    if (rc3 || rcfb) rc = rc3 ? rc3 : rcfb;

done:
    probe_log("STOP rc=%d\n", rc);
    int cleanup = probe_gpu_shutdown();
    probe_log("DONE rc=%d cleanup=%d\n", rc, cleanup);
    sceKernelExitProcess((rc || cleanup) ? 1 : 0);
    return (rc || cleanup) ? 1 : 0;
}
