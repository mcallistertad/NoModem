#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Offline tests. The fake SDK headers are scoped to these host builds.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .build
out=$(mktemp -d "$PWD/.build/usim-tests-XXXXXX")
mode=${1:-test}
compiler=${CC:-cc}
flags=(-std=c11 -Wall -Wextra -Werror -Icomponents/usim/include -Icomponents/usim/tests/fakes)
case "$mode" in
    test) ;;
    sanitize) flags+=(-O1 -g "-fsanitize=address,undefined" -fno-sanitize-recover=all) ;;
    coverage)
        compiler=${CC:-clang}
        flags+=(-O0 -g -fprofile-instr-generate -fcoverage-mapping)
        if [[ $(uname) == Darwin ]]; then
            cov=$(xcrun --find llvm-cov)
            profdata=$(xcrun --find llvm-profdata)
        else
            cov=llvm-cov
            profdata=llvm-profdata
        fi
        ;;
    *) echo "Usage: $0 [test|sanitize|coverage]" >&2; exit 2 ;;
esac

run_test() {
    local name=$1
    shift
    "$compiler" "${flags[@]}" "components/usim/tests/${name}_test.c" "$@" -o "$out/$name"
    LLVM_PROFILE_FILE="$out/$name.profraw" "$out/$name"
}
run_test usim components/usim/usim.c
run_test sec1210 components/usim/sec1210.c components/usim/usim.c
run_test tpdu components/usim/usim.c
run_test pcsc components/usim/usim.c
run_test esp_probe

# The firmware must refuse to share the reader UART with the console.
if "$compiler" "${flags[@]}" -DCONFIG_ESP_CONSOLE_UART_NUM=1 -fsyntax-only \
    apps/usim_probe/main/main.c 2>"$out/console.log"; then
    echo "Expected the UART1 console conflict to fail compilation" >&2
    exit 1
fi
grep -q 'USIM reader needs UART1' "$out/console.log" || { cat "$out/console.log" >&2; exit 1; }

if [[ $mode == coverage ]]; then
    "$profdata" merge -sparse "$out"/*.profraw -o "$out/tests.profdata"
    objects=("$out/usim" -object "$out/sec1210" -object "$out/tpdu" -object "$out/pcsc" -object "$out/esp_probe"
        -instr-profile="$out/tests.profdata")
    core=(components/usim/usim.c components/usim/sec1210.c)
    all=("${core[@]}" scripts/usim_probe.c apps/usim_probe/main/main.c)
    "$cov" report "${objects[@]}" "${core[@]}" | tee "$out/core.txt"
    "$cov" report "${objects[@]}" "${all[@]}" | tee "$out/summary.txt"
    "$cov" show "${objects[@]}" "${all[@]}" -show-branches=count -show-expansions -show-line-counts-or-regions \
        -format=html -output-dir="$out/report" -project-title="NoModem USIM host tests (simulated hardware)"
    echo "Coverage report at $out/report/index.html"
fi
