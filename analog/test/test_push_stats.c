/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>
#include "push_stats.h"

int main(void)
{
    push_stats_t stats = {0};
    push_record(&stats, -1);
    push_record(&stats, 1);
    if (push_accepted(&stats) || push_failed(&stats) != 2)
        return 1;
    push_record(&stats, 0);
    if (push_accepted(&stats) != 1 || push_failed(&stats) != 2)
        return 1;
    puts("display push accounting passed");
    return 0;
}
