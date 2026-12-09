#!/bin/bash
# Runs main/plog.c on this computer against a flash in memory, under AddressSanitizer (inc/ holds the ESP-IDF stubs).
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/../../.." && pwd)
O=${1:-$R/build/host-plog}; mkdir -p "$O"
CC=${CC:-$(command -v clang || command -v gcc)}
"$CC" -Wall -Wno-unused-variable -fsanitize=address,undefined -g -I"$T/inc" -I"$R/main" "$T/test.c" "$R/main/plog.c" -o "$O/plog_test"
ASAN_OPTIONS=detect_leaks=0 "$O/plog_test"
