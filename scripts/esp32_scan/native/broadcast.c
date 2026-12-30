// SPDX-License-Identifier: AGPL-3.0-or-later
/* One fully independent broadcast decode per process. No receiver, no
 * connection state, and only the system information RNTI. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "esp_sdr/dl_decode.h"
#include "lte_phy_internal.h"
#include "lte20.h"
#include "scan.h"

#define l20_unpack_pie unpack
#define l20_resamp_pie resamp
#include "pie_model.h"
#undef l20_unpack_pie
#undef l20_resamp_pie

void l20_unpack_pie(uint32_t *w, int quads) { unpack(w, quads); }
const int16_t *l20_resamp_pie(const int16_t *x, int16_t *out, const int16_t *coef,
                             const int32_t *step, int n, int shift)
{
    return resamp(x, out, coef, step, n, shift);
}

void esp_sdr_rx_span_copy(const struct esp_sdr_rx_span *s, size_t from, size_t n, uint32_t *out)
{
    if (from > s->count || n > s->count - from) abort();
    memcpy(out, s->seg[0].words + from, sizeof(*out) * n);
}

static int read_si(const uint32_t *words, int n, int start, int pci, int prb, int ports,
                   int ext, int resource, uint8_t *payload, size_t capacity)
{
    if (prb == 50) {
        esp_sdr_dl_set_ports(ports);
        if (esp_sdr_cell_regs_build(pci, resource, ext)) return -1;
        return esp_sdr_si_from_capture(words, n, start, 5, payload, capacity);
    }
    if (lte20_cell_set(pci, ports, resource, ext, prb)) return -1;
    const struct esp_sdr_rx_span span = {
        .segs = 1, .count = n, .seg[0] = {.words = words, .count = n}
    };
    const struct lte20_request req = {.rnti = 0xffff, .want = LTE20_WANT_DL};
    struct lte20_control ctl = {0};
    if (lte20_control(&span, start, 5, &req, &ctl) || !ctl.dl_found) return 0;
    return lte20_pdsch(&span, start, 5, &ctl, &ctl.dl, payload, capacity);
}

int main(void)
{
    /* Native-endian int32 header then one contiguous capture of packed I/Q.
     * prb=0 requests a MIB, otherwise decode just SIB1 using that MIB. */
    int32_t h[7];
    static uint32_t words[42000];
    if (fread(h, sizeof(*h), 7, stdin) != 7) return 2;
    const int pci = h[0], n = h[1], start = h[2], prb = h[3];
    const int ports = h[4], ext = h[5], res = h[6];
    if (pci < 0 || pci > 503 || n < 1 || n > 42000 || start < -7760 || start > n ||
        fread(words, sizeof(*words), n, stdin) != (size_t)n || pusch_arena_init()) return 2;
    esp_sdr_dl_set_pci(pci);
    esp_sdr_dl_set_cfo(0);
    if (!prb) {
        struct esp_sdr_mib m = {0};
        /* Last useful sample of symbol 10 at 15.36 MS/s, with the
         * right interpolation neighbour at 16 MS/s. */
        if ((start + 12071) * 25 / 24 + 1 >= n) return 0;
        if (esp_sdr_mib_decode(words, n, start, &m) == 1 && m.ok && m.nprb > 0)
            printf("{\"prb\":%d,\"ports\":%d,\"phich_ext\":%d,\"phich_res\":%d,\"sfn\":%d}\n",
                   m.nprb, m.ports, m.phich_ext, m.phich_res, m.sfn);
        return 0;
    }
    if ((prb != 50 && prb != 75 && prb != 100) || (ports != 2 && ports != 4) ||
        ext < 0 || ext > 1 || res < 0 || res > 3) return 2;
    if (start < 0 || (prb == 50 ? (start + 15359) * 25 / 24 + 1 >= n : start + 40000 > n)) return 0;
    uint8_t payload[256];
    struct sib1_info si;
    const int len = read_si(words, n, start, pci, prb, ports, ext, res, payload, sizeof payload);
    if (len <= 0 || sib1_cell(payload, len, &si) || si.tdd) return 0;
    printf("{\"band\":%d,\"plmns\":[", si.band);
    for (int i = 0; i < si.nplmn; i++)
        printf("%s\"%03d-%0*d\"", i ? "," : "", si.plmn[i].mcc, si.plmn[i].mnc_digits, si.plmn[i].mnc);
    puts("]}");
    return 0;
}
