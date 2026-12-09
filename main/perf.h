#pragma once
#include <stdint.h>

/* Where the time goes, logged every few seconds while anything is drawn (ui.c): frames on the panel and how long one
 * takes (LVGL drawing and sending it), and how long the eyes and the props take to paint theirs. */
typedef struct {
	uint32_t n;
	uint64_t us;
} perf_t;

extern perf_t perf_refr, perf_eyes, perf_prop;

static inline void perf_add(perf_t *p, int64_t us)
{
	p->n++;
	p->us += (uint64_t)us;
}
