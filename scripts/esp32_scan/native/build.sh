#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Build the existing receive decoders for the host, without ESP-IDF or a radio.
set -eu
cd "$(dirname "$0")/../../.."
here=scripts/esp32_scan/native
phy=components/common/lte_phy
wide=components/modem/lte20
enb=components/tower/enb
out=.build/esp32-scan
mkdir -p "$out"
tmp=$(mktemp -d "$out/build.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
case $(uname -s) in
    Darwin) strip=-Wl,-dead_strip ;;
    *) strip=-Wl,--gc-sections ;;
esac
# Clang cannot fold libm calls in C initializers. Evaluate the original FFT
# tables once as C++ initializers, without the device-specific DRAM section.
sed -e 's/static const int16_t/extern const int16_t/g' -e 's/, section(".dram1.lte_fft")//g' \
    "$phy/fft_table.h" > "$tmp/tables.cc"
"${CXX:-c++}" -O2 -c "$tmp/tables.cc" -o "$tmp/tables.o"
sed 's@#include "fft_table.h"@extern const int16_t fft_table[], fft_coarse[], fft_fine[];@' \
    "$phy/dft_pruned.c" > "$tmp/dft.c"
set -- "$tmp/dft.c" "$tmp/tables.o" "$enb/host/host_stubs.c" apps/cell_scan/main/sib1.c
for name in cell_regs sequence vecstub crc cbsegm tc_interl_lte rm_turbo ra turbo turbo_ref lte_tables; do
    set -- "$@" "$phy/$name.c"
done
"${CC:-cc}" -std=gnu11 -O2 -fno-strict-aliasing -ffunction-sections -fdata-sections \
    -Wno-unknown-attributes -D_GNU_SOURCE -DPUSCH_ARENA_BYTES=65536 -include "$here/compat.h" \
    -I"$enb/host/stub" -I"$phy" -I"$phy/include" -Icomponents/common/nr/host \
    -Icomponents/common/esp_sdr/include -Icomponents/common/sdr_os/include -Iapps/cell_scan/main \
    -I"$wide/include" -I"$wide" "$@" "$phy/dl_rar.c" "$wide/lte20_front.c" \
    "$wide/lte20_pdcch.c" "$wide/lte20_pdsch.c" "$here/broadcast.c" "$strip" -lm -o "$tmp/broadcast"
mv "$tmp/broadcast" "$out/broadcast"
