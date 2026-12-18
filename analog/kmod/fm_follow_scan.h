/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FM_FOLLOW_SCAN_H
#define FM_FOLLOW_SCAN_H

/* Relative bits 0/1/2 = current/next/next+1 changed. Single producer. */
static uint32_t scan_masks[8], scan_deferred, scan_merged, scan_unconfirmed;

/* Experimental 3-slot scan follower. Keep the same publication, statistics and
 * sleep primitives as fm_thread_fn. A changed head indicates a START, not a
 * completed slot. Never infer that an intervening head also changed. */
static void fm_follow_scan(uint8_t *slots[3], uint32_t saved[3][8], int cur,
                           unsigned long long grid)
{
    const uint32_t ms = 1000000U;
    int valid = 0, closed = 0, uncertain = 0, tentative = 0;
    uint32_t pending = 3; /* physical index, or none */
    while (!kthread_should_stop() && fm_readers_active()) {
        uint32_t dt = (uint32_t)(sched_clock() - grid);
        uint32_t changed[3], n, first, last, span, i, late, bin;
        unsigned long long now;
        uint32_t unconfirmed = 3;

        fm_stats_maybe_print();
        if (dt > FM_GAP_NS) {
            g_st_gap_resync++;
            return;
        }
        /* No slot can be due before one whole millisecond. Keep the
         * origin fixed even when a header is visible ahead of time. */
        if (dt < ms) {
            sleep_ns(ms - dt);
            continue;
        }
        /* The initial sync poll can see the edge up to a poll late [S].
         * Near a boundary, wait for the grid before consuming head changes.
         * Adding slack to the fill count alone can invent a whole slot. */
        if (dt % ms >= 940000U) {
            sleep_ns(ms - dt % ms);
            continue;
        }
        for (i = 0; i < 3; i++)
            changed[i] = (uint32_t)slot_head_changed(slots[i], saved[i]);
        /* Preserve the physical observation histogram before merging a
         * deferred start with any subsequent write to the same header. */
        if (changed[0] || changed[1] || changed[2])
            scan_masks[changed[cur] | (changed[(cur + 1) % 3] << 1) |
                       (changed[(cur + 2) % 3] << 2)]++;
        if (pending < 3) {
            if (!changed[pending])
                unconfirmed = pending;
            scan_merged += changed[pending];
            changed[pending] = 1;
            pending = 3;
        }
        n = changed[0] + changed[1] + changed[2];
        if (!n) {
            if (!closed && !uncertain && dt > 1300000U) {
                /* saved[] already holds the pre-demod heads. Snapshotting
                 * again here could hide a restart during demodulation. */
                /* A deferred start with neither a second write nor a
                 * successor may have been a header-only update at a pause.
                 * Do not replay old IQ from the previous lap. */
                if (tentative) {
                    fm_publish_gap(1);
                    scan_unconfirmed++;
                } else {
                    fm_publish_slot(slots[cur], &g_fm_dem, valid, FM_PAUSE_TAIL_BLANK);
                }
                closed = 1;
                valid = 0;
            }
            if (closed || uncertain)
                usleep_range(80, 110);
            else
                usleep_range(40, 60);
            continue;
        }
        if (n == 3 || (uncertain && n != 1)) {
            /* No ordering after a full lap. Wait for one unambiguous edge
             * and account for the unreadable interval as missing time. */
            uncertain = 1;
            valid = 0;
            continue;
        }
        now = sched_clock();
        dt = (uint32_t)(now - grid);
        if (dt > FM_GAP_NS) {
            g_st_gap_resync++;
            return;
        }
        for (first = 0; first < 3; first++)
            if (changed[first] && !changed[(first + 2U) % 3U])
                break;
        last = (first + n - 1U) % 3U;
        /* Anchor to the old grid and count only whole intervals. */
        span = dt / ms;
        if (span < n) {
            /* Two adjacent starts but only one elapsed interval. Carry
             * the newer start to the next tick instead of publishing it
             * twice if its header changes again. Real two-slot catch-up
             * (span >= 2) is unchanged. */
            pending = last;
            last = first;
            n = 1;
            scan_deferred++;
        }
        bin = dt < 800000U ? 0 : dt < 1200000U ? 1 : dt < 1800000U ? 2 :
              dt < 2500000U ? 3 : dt < 5000000U ? 4 : 5;
        late = dt > ms ? dt - ms : 0;
        g_st_edge_hist[bin]++;
        g_st_late_hist[late < 100000U ? 0 : late < 300000U ? 1 : late < ms ? 2 : 3]++;
        note_edge(now);

        if (uncertain) {
            fm_publish_gap(span - (uint32_t)closed);
        } else {
            int pause = closed || span > n || first != ((uint32_t)cur + 1U) % 3U;
            if (!closed) {
                /* [S] Reserve 750 us for scan demod before the next wrap.
                 * This is a margin, not a measured worst-case guarantee. */
                if (tentative && pause) {
                    fm_publish_gap(1);
                    scan_unconfirmed++;
                    valid = 0;
                } else if (changed[cur] || (n == 2 && dt > 2250000U)) {
                    fm_publish_gap(1);
                    valid = 0;
                } else {
                    fm_publish_slot(slots[cur], &g_fm_dem, valid,
                                    pause ? FM_PAUSE_TAIL_BLANK : 0U);
                    valid = 1;
                }
            }
            if (pause) {
                fm_publish_gap(span - n);
                valid = 0;
            }
            if (n == 2) {
                g_fm_missed++;
                fm_publish_slot(slots[first], &g_fm_dem, valid, 0U);
                valid = 1;
            }
        }
        tentative = last == unconfirmed;
        cur = (int)last;
        closed = uncertain = 0;
        grid += span * ms;
    }
}
#endif
