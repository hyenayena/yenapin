#!/bin/bash
# Runs the pin's talk (main/main.c, main/audio.c) on this computer in real time, under AddressSanitizer: presses of the
# lower key against a made-up yena, speaker and microphone (inc/ holds the ESP-IDF stubs, on POSIX threads). Needs the
# managed components (`idf.py build` or `idf.py reconfigure`) for cJSON. Takes about half a minute.
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/../../.." && pwd)
O=${1:-$R/build/host-talk}; mkdir -p "$O"
CC=${CC:-$(command -v clang || command -v gcc)}
J=$R/managed_components/espressif__cjson/cJSON
# main.c calls much that a talk never reaches: that stays unresolved
case $(uname) in Darwin) L=-Wl,-undefined,dynamic_lookup ;; *) L=-Wl,--unresolved-symbols=ignore-all ;; esac
"$CC" -Wall -Wno-unused-function -Wno-unused-variable -Wno-deprecated-declarations -fsanitize=address,undefined -g -I"$T/inc" -I"$J" -I"$R/main" "$T/test.c" "$J/cJSON.c" -o "$O/talk_test" -lpthread -lm $L
ASAN_OPTIONS=detect_leaks=0 "$O/talk_test"
