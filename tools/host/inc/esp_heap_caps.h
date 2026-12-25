#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_INTERNAL 4
#define heap_caps_malloc(n, c) malloc(n)
#define heap_caps_calloc(n, s, c) calloc(n, s)
#define heap_caps_realloc(p, s, c) realloc(p, s)
#define heap_caps_free(p) free(p)
#define MALLOC_CAP_DMA 8
#define heap_caps_get_largest_free_block(c) ((size_t)1 << 30)
#define heap_caps_get_free_size(c) ((size_t)1 << 30)
