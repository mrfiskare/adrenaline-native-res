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

    int rc2 = run_probe2();
    int rc5 = run_probe5();
    int rc3 = run_probe3();

    probe_log("PROBE_SUMMARY rc2=%d rc5=%d rc3=%d\n", rc2, rc5, rc3);
    if (rc2 || rc5 || rc3) rc = rc2 ? rc2 : (rc5 ? rc5 : rc3);

done:
    probe_log("STOP rc=%d\n", rc);
    int cleanup = probe_gpu_shutdown();
    probe_log("DONE rc=%d cleanup=%d\n", rc, cleanup);
    sceKernelExitProcess((rc || cleanup) ? 1 : 0);
    return (rc || cleanup) ? 1 : 0;
}
