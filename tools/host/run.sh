#!/bin/bash
# Runs the pin's UI (ui*.c, eyes.c, prop.c, emoji.c with the real LVGL) on this computer under AddressSanitizer: boot screens in
# quick succession, the chat, settings, emotions, keyboard, swipes, asks, an update, idling. Any LVGL check that fails
# or any use of freed memory stops it with a trace. Needs clang and a firmware build (`idf.py build`) for the config
# and the managed components. Frames are written as PPM images to the output folder.
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/../.." && pwd); L=$R/managed_components/lvgl__lvgl
O=${1:-$R/build/host}; mkdir -p "$O/obj" "$O/inc"
[ -f "$R/build/config/sdkconfig.h" ] || { echo "Build the firmware first (idf.py build)"; exit 1; }
grep -vE "CONFIG_LV_OS_FREERTOS|CONFIG_LV_OS_NONE|CONFIG_LV_USE_FREERTOS|CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT|CONFIG_LV_DEF_REFR|CONFIG_LV_ASSERT_HANDLER" "$R/build/config/sdkconfig.h" > "$O/inc/host_sdkconfig.h"
cat >> "$O/inc/host_sdkconfig.h" <<'X'
#define CONFIG_LV_OS_PTHREAD 1
#define CONFIG_LV_USE_ASSERT_OBJ 1
#define CONFIG_LV_USE_ASSERT_STYLE 1
#define CONFIG_LV_ASSERT_HANDLER_INCLUDE <stdint.h>
#define CONFIG_LV_ASSERT_HANDLER __builtin_trap();
#define CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT 2
#define CONFIG_LV_DEF_REFR_PERIOD 33
X
M=$R/main
cat > "$O/blobs.s" <<X
.section __DATA,__const
X
blob() { printf '.globl _binary_%s_start, _binary_%s_end\n_binary_%s_start: .incbin "%s"\n_binary_%s_end:\n' "$1" "$1" "$1" "$2" "$1" >> "$O/blobs.s"; }
blob Inter_Regular_ttf "$M/fonts/Inter-Regular.ttf"; blob Inter_SemiBold_ttf "$M/fonts/Inter-SemiBold.ttf"; blob emoji_bin "$M/emoji/emoji.bin"
for e in calm angry sad sleepy listening thinking speaking oops; do blob ${e}_json "$M/eyes/$e.json"; done
export INC="-DLV_CONF_SKIP -DLV_CONF_KCONFIG_EXTERNAL_INCLUDE=\"host_sdkconfig.h\" -I$O/inc -I$T/inc -I$L -I$L/src -I$R/managed_components/espressif__cjson/cJSON -I$M"
export SAN="-O1 -g -fsanitize=address -fno-omit-frame-pointer" O
if [ ! -f "$O/obj/.lvgl" ]; then
	find "$L/src" -name "*.c" | xargs -P 8 -n 1 bash -c 'clang $SAN -w $INC -c "$0" -o "$O/obj/lv_$(echo "$0" | md5 -q 2>/dev/null || echo "$0" | md5sum | cut -c1-32).o"'
	clang $SAN -w $INC -c "$R/managed_components/espressif__cjson/cJSON/cJSON.c" -o "$O/obj/cjson.o"
	touch "$O/obj/.lvgl"
fi
for f in $(cd "$M" && ls ui*.c | sed 's/\.c$//') eyes eyes_draw sip slice emoji prop; do clang $SAN -Wall -Wno-unused-function -Wno-unused-variable $INC -c "$M/$f.c" -o "$O/obj/m_$f.o"; done
clang $SAN -w $INC -c "$T/harness.c" -o "$O/obj/harness.o"
clang -c "$O/blobs.s" -o "$O/obj/blobs.o"
clang $SAN "$O"/obj/*.o -o "$O/harness" -lm
cd "$O" && ./harness
