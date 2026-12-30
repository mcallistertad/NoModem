// SPDX-License-Identifier: AGPL-3.0-or-later
/* Offline only. Render the in-tree test cell's subframes 0 and 5 to
 * stdout at 40 MS/s. No radio libraries, device or external recording. */
#include <stdio.h>
#include "enb_beacon.h"

int main(void)
{
    const struct enb_cell cell = {.pci = ENB_PCI, .peak = 300};
    static struct enb_dl1a si;
    static float grid[2 * ENB_FFT];
    static int16_t iq[2 * ENB_SF_OUT];
    if (enb_beacon_sib1(&si, &cell)) return 1;
    for (int sf = 0; sf <= 5; sf += 5) {
        struct enb_beacon ctx = enb_beacon_ctx(&cell, sf, sf ? &si : NULL, grid);
        if (enb_build_window_cb(&cell, sf, 0, ENB_SF_OUT, enb_beacon_provider,
                                &ctx, 0.0f, NULL, iq)) return 1;
        enb_frame_release();
        if (fwrite(iq, 1, sizeof iq, stdout) != sizeof iq) return 1;
    }
    return 0;
}
