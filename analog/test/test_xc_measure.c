/* SPDX-License-Identifier: GPL-2.0-only */
/* Counter accounting test only. No target cycles are measured here. */
#include <assert.h>
#define XC_SELFTEST
#define XC_NO_MAIN
#include "leaf.c"

static uint32_t tick = UINT32_MAX-10, calls;
static uint32_t counter(void)
{
    if (calls++ & 1U) tick += calls/2;
    return tick;
}
static uint32_t stalled(void) { return 100; }
static uint32_t overflow(void) { tick += 0x80000000U; return tick; }

int main(void)
{
    struct xc_measurement report;
    assert(xc_measure(counter, &report) == 0);
    assert(report.digest == 0xcb0988ccU && calls == 240);
    assert(report.total == 7260 && report.worst == 120);
    assert(xc_measure(stalled, &report) == 2 && !report.total && !report.worst);
    assert(xc_measure(overflow, &report) == 2 && !report.total && !report.worst);
    assert(xc_selftest() == 0);
    return 0;
}
