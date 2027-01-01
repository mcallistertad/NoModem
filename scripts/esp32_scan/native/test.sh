#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
set -eu
cd "$(dirname "$0")/../../.."
here=scripts/esp32_scan/native
phy=components/common/lte_phy
enb=components/tower/enb
out=.build/esp32-scan
sh "$here/build.sh"
"${CC:-cc}" -std=gnu11 -O2 -Wall -I"$enb/host/stub" -I"$enb" -I"$phy" -I"$phy/include" \
    -Icomponents/common/esp_sdr/include -Icomponents/common/sdr_os/include \
    "$here/fixture.c" "$enb/enb_frame.c" "$enb/enb_grid.c" "$enb/enb_beacon.c" \
    "$enb/enb_code.c" "$enb/enb_pbch.c" "$enb/enb_sib1.c" "$enb/enb_sib2.c" \
    "$phy/sequence.c" "$phy/cell_regs.c" "$phy/tc_interl_lte.c" "$phy/rm_turbo.c" "$phy/cbsegm.c" \
    "$phy/turbo.c" "$phy/turbo_ref.c" \
    "$phy/vecstub.c" "$enb/host/host_stubs.c" -lm -o "$out/fixture"
"${CC:-cc}" -std=c11 -Wall -Wextra -Iapps/cell_scan/main -Icomponents/common/esp_sdr/include \
    apps/cell_scan/tests/sib1_test.c apps/cell_scan/main/sib1.c -o "$out/sib1_test"
"$out/sib1_test"
"${PYTHON:-python3}" -m unittest discover -s scripts/esp32_scan
