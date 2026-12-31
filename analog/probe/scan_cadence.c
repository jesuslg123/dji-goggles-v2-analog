/* SPDX-License-Identifier: GPL-2.0-only */
/* Replay saved scan-refresh wait4 logs without accessing the radio. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct history {
    double recent[4];
    unsigned count;
};

static unsigned cooldown(const struct history *h, int adaptive)
{
    if (!adaptive || h->count < 4)
        return 200;
    double slowest = 0;
    for (unsigned i = 0; i < 4; i++)
        if (h->recent[i] > slowest)
            slowest = h->recent[i];
    /* [S] Aim for 1.8 s between completions. Never retry faster than
     * the 200 ms reference. Cap added idle time if the next run slows. */
    if (slowest >= 1600)
        return 200;
    if (slowest <= 1200)
        return 600;
    return (unsigned)(1800 - slowest);
}

static void record(struct history *h, double wall)
{
    h->recent[h->count++ % 4] = wall;
}

static int replay(FILE *file)
{
    char line[256];
    struct history h = {0};
    double elapsed[2] = {0}, cpu = 0, previous = -1;
    unsigned late[2] = {0};
    while (fgets(line, sizeof(line), file)) {
        double start, wall, user, sys;
        int status;
        char extra;
        if (sscanf(line, "%lf %lf %lf %lf %d %c", &start, &wall, &user, &sys, &status, &extra) != 5 ||
            !(start > previous && start < 1e15 && wall > 0 && wall < 1e9 &&
              user >= 0 && user < 1e9 && sys >= 0 && sys < 1e9) || status) {
            fprintf(stderr, "invalid or failed refresh at row %u\n", h.count + 1);
            return 1;
        }
        previous = start;
        for (int policy = 0; policy < 2; policy++) {
            double cycle = cooldown(&h, policy) + wall;
            elapsed[policy] += cycle;
            late[policy] += cycle > 2000;
        }
        cpu += user + sys;
        record(&h, wall);
    }
    if (ferror(file) || !h.count)
        return 1;
    for (int policy = 0; policy < 2; policy++)
        printf("%s calls=%u mean_cycle_ms=%.1f cpu_pct=%.2f over_2s=%u\n",
               policy ? "adaptive" : "fixed", h.count, elapsed[policy] / h.count,
               100 * cpu / elapsed[policy], late[policy]);
    return 0;
}


int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--replay")) {
        FILE *file = fopen(argv[2], "r");
        if (!file) {
            perror(argv[2]);
            return 1;
        }
        int result = replay(file);
        fclose(file);
        return result;
    }
    fprintf(stderr, "usage: %s --replay WAIT4_LOG\n", argv[0]);
    return 2;
}
