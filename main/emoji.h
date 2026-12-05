#pragma once
#include "lvgl.h"

/* An image font with the Noto emoji (emoji/emoji.bin) for a text font of `size` px, falling back to `fallback`. */
lv_font_t *emoji_font(int size, const lv_font_t *fallback);
