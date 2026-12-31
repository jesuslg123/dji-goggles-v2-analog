/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_dma.c: Out-of-tree Linux 4.9.130 kernel module exposing:
 *   - /dev/analog_iq : raw baseband SRAM IQ ring (3 x 1 ms slots from 0xFAD76780)
 *   - /dev/analog_fm : continuous int16 FM baseband stream at 30.72 / FM_DECIM Msps.
 *                      A SCHED_FIFO kthread follows the 3-slot hardware ring, demodulates every
 *                      slot and appends it to a 128 ms ring; read() copies from that ring, so
 *                      user-space decode/present time no longer creates gaps in the signal.
 *
 * The ring is read through ioremap_cache() + v7_flush_kern_dcache_area() (~388 MB/s fresh-IQ
 * throughput [C], vs 6.6 MB/s through Strongly-Ordered /dev/mem [C]): the CPU already reads it
 * through the cache, which is the win user-space projects get from a DMA shadow ring in
 * cacheable memory. ARMv7 CONFIG_CPU_SW_DOMAIN_PAN DACR uaccess bracketing for arm_copy_to_user().
 *
 * IQ_RING_DECIM=2 (build.sh IQ_RING=scan) builds for the radio's 15.36 Msps scan ring instead of
 * the 30.72 Msps watch ring: half the SRAM bytes, half the cache maintenance and no /2 stage on
 * the A7. The geometry of that ring (3 x 61,440 B slots from 0xFAD76780) comes from another
 * project's notes and is not yet checked on our goggles [?].
 */
#include <stddef.h>
#include <stdint.h>

/* Every call into analog_neon.o is bracketed by these (see fm_slot.h). */
extern void kernel_neon_begin(void);
extern void kernel_neon_end(void);
#define FM_NEON_ENTER() kernel_neon_begin()
#define FM_NEON_EXIT() kernel_neon_end()
#include "fm_slot.h"

/* Kernel ABI exports (verified in /proc/kallsyms on 4.9.130-rt125-647248-g7084ccf23c3c) */
extern void *ioremap_cache(unsigned long phys_addr, size_t size);
extern void iounmap(volatile void *addr);
extern void v7_flush_kern_dcache_area(void *addr, size_t size);
extern unsigned long arm_copy_to_user(void *to, const void *from, unsigned long n);
extern unsigned long long sched_clock(void);
extern int misc_register(void *misc);
extern void misc_deregister(void *misc);
extern int printk(const char *fmt, ...);

/*
 * Hardware IQ ring geometry (watch ring verified via ring_period on DJI Goggles V2 [C]):
 *   Start:  0xFAD76780
 *   Period: 3.000 ms = 3 x 1.000 ms subframes of IQ_SLOT_BYTES (analog_neon.h)
 *           watch 30.72 Msps: 3 x 122,880 B = 0x5A000 B, end 0xFADD0780
 *           scan  15.36 Msps: 3 x  61,440 B = 0x2D000 B, end 0xFADA3780 [?]
 * Only this already-used window is mapped; nothing at or past 0xFAF00000 is touched.
 */
#define IQ_MAP_BASE    0xFAD76000UL
#define IQ_MAP_SIZE    0x0005B000UL /* 0xFAD76000..0xFADD1000 (372,736 B) */
#define IQ_DATA_OFF    0x00000780UL /* 0xFAD76780 */
#define IQ_NUM_SLOTS   3U
#define IQ_DATA_BYTES  (IQ_SLOT_BYTES * IQ_NUM_SLOTS)

#if IQ_DATA_OFF + IQ_DATA_BYTES > IQ_MAP_SIZE
#error "IQ ring does not fit the mapped window"
#endif

/*
 * FM output rate: 30.72 Msps / FM_DECIM (analog_neon.h). 3 -> 10.24 Msps (10,240 samples / 20,480 B per
 * 1 ms slot): Nyquist 5.12 MHz, so both NTSC (3.58 MHz) and PAL (4.43 MHz) colour subcarriers are
 * represented without aliasing into luma, ~540 active samples per line.
 */
#define FM_SLOT_BYTES   (FM_SLOT_SAMPLES * sizeof(int16_t))

#define MISC_DYNAMIC_MINOR 255
#define EAGAIN 11
#define EFAULT 14
#define EINVAL 22
#define ENODEV 19

/* Exact struct file_operations (120 bytes, verified from linux_fusion.ko DWARF) */
struct k_file_operations {
    void *owner;                                                              /* +0  */
    void *llseek;                                                             /* +4  */
    long (*read)(void *filp, char *buf, size_t count, long long *ppos);       /* +8  */
    uint8_t pad[120 - 12];
};

/* Standard Linux 4.9 ARM32 struct miscdevice (zero-padded to 64 bytes) */
struct k_miscdevice {
    int minor;                            /* +0  */
    const char *name;                     /* +4  */
    const struct k_file_operations *fops; /* +8  */
    uint8_t pad[64 - 12];
};

/* Exact struct module layout (verified from gpio_keys.ko) */
struct __attribute__((aligned(64))) kernel_module_stub {
    uint8_t pad0[0x0C];
    char name[0xE8 - 0x0C];
    int (*init)(void);
    uint8_t pad1[0x1EC - 0xEC];
    void (*exit)(void);
    uint8_t pad2[0x200 - 0x1F0];
};

static uint8_t *g_iq_map;

extern struct kernel_module_stub __this_module;

/* Standard Linux 4.9 ARMv7 CONFIG_CPU_SW_DOMAIN_PAN uaccess wrapper (verified in linux_fusion.ko) */
static inline unsigned long uaccess_save_and_enable(void)
{
    unsigned long old_domain, new_domain;
    __asm__ volatile("mrc p15, 0, %0, c3, c0, 0" : "=r"(old_domain));
    new_domain = (old_domain & ~12UL) | 4UL;
    __asm__ volatile("mcr p15, 0, %0, c3, c0, 0\n\tisb" : : "r"(new_domain) : "memory");
    return old_domain;
}

static inline void uaccess_restore(unsigned long old_domain)
{
    __asm__ volatile("mcr p15, 0, %0, c3, c0, 0\n\tisb" : : "r"(old_domain) : "memory");
}

static inline int slot_head_changed(uint8_t *slot_ptr, uint32_t saved[8])
{
    volatile uint32_t *p = (volatile uint32_t *)slot_ptr;
    int i, diff = 0;

    v7_flush_kern_dcache_area(slot_ptr, 32);
    for (i = 0; i < 8; i++) {
        uint32_t v = p[i];
        if (v != saved[i]) {
            saved[i] = v;
            diff = 1;
        }
    }
    return diff;
}

static inline void slot_head_snapshot(uint8_t *slot_ptr, uint32_t saved[8])
{
    volatile uint32_t *p = (volatile uint32_t *)slot_ptr;
    int i;

    v7_flush_kern_dcache_area(slot_ptr, 32);
    for (i = 0; i < 8; i++)
        saved[i] = p[i];
}

static uint32_t g_st_squelch; /* samples the NEON demod marked as dead carrier */

/*
 * Per-slot CPU cost, printed every 30 s (us, mean and max): `inv` is the cache maintenance of the
 * slot, `touch` (FM_TOUCH builds only) reads one word per cache line first so the SRAM line fills
 * are timed on their own, `dem` is the demodulator (math, plus the line fills when not touched).
 * This is the measurement that decides whether a DMA copy to DDR could still pay off.
 */
static uint32_t g_st_n, g_st_inv_sum, g_st_inv_max, g_st_touch_sum, g_st_touch_max;
static uint32_t g_st_dem_sum, g_st_dem_max;

static inline void st_cost(uint32_t ns, uint32_t *sum, uint32_t *max)
{
    *sum += ns / 1000U;
    if (ns > *max)
        *max = ns;
}

/*
 * X1643 AGC: with a strong nearby VTX the front end cycles through three ~30 dB gain steps
 * (IQ RMS ~4000 (12-bit clipping) / ~120 / ~8). Measured with grab_3states on a live AIR65 on R1:
 * all three steps carry the same video (line autocorrelation 0.63..0.77), so the old absolute
 * IQ-power squelch (128..512) blanked ~25-40 % of the video for nothing. The conj-product
 * discriminator is amplitude-invariant; the only squelch left is for genuinely dead IQ.
 */

/*
 * /dev/analog_iq read(): reads fresh raw IQ bytes from [0xFAD76780 + off, +count].
 */
static long analog_iq_read(void *filp, char *user_buf, size_t count, long long *ppos)
{
    size_t off;
    uint8_t *src;
    unsigned long dacr, rem;
    (void)filp;

    if (!g_iq_map)
        return -ENODEV;

    off = (ppos && *ppos > 0) ? (size_t)(*ppos) : 0;
    if (off >= IQ_DATA_BYTES)
        off = 0;
    if (count > IQ_DATA_BYTES - off)
        count = IQ_DATA_BYTES - off;
    if (count == 0)
        return 0;

    src = g_iq_map + IQ_DATA_OFF + off;
    v7_flush_kern_dcache_area(src, count);
    dacr = uaccess_save_and_enable();
    rem = arm_copy_to_user(user_buf, src, count);
    uaccess_restore(dacr);
    if (rem != 0)
        return -EFAULT;

    if (ppos)
        *ppos = (long long)(off + count);
    return (long)count;
}

/*
 * ---- Continuous FM producer (kthread) ----
 *
 * The hardware IQ ring is only 3 ms deep, so any gap in reading it loses signal. Instead of
 * capturing bursts inside read(), a SCHED_FIFO kthread follows the DMA slot by slot, demodulates
 * every completed 1 ms slot and appends it to a 64 ms FM ring (g_fm_ring). read() just copies
 * from that ring, so user space can decode/present at its own pace without dropping samples
 * (as long as it stays < ~60 ms behind).
 *
 * The producer sleeps with usleep_range() between slot edges (it only polls ~150 us around each
 * 1 ms edge) and idles completely when nobody has read for FM_IDLE_NS.
 */
#define FM_RING_SLOTS   128U                     /* 128 ms of FM int16 */
#define FM_RING_MASK    (FM_RING_SLOTS - 1U)
#define FM_POS_SHIFT    15                       /* f_pos = ((seq + 1) << 15) | byte-in-slot (slot <= 32 KiB) */
#define FM_THREAD_PRIO  70                       /* above irq threads (50), below watchdog (99) */
#define FM_IDLE_NS      300000000ULL             /* stop following the DMA 300 ms after last read */
#define FM_EDGE_LEAD_NS 850000U                  /* sleep until ~150 us before the next edge */
#define FM_GAP_NS       18000000ULL              /* no edge for 18 ms -> resync (keeps 6-15 ms pauses continuous) */
#define FM_PAUSE_WAKE_NS 3850000U                /* radio pause: edge resumes ~4 ms after the last */
#define FM_PAUSE_MIN_NS  2600000U                /* edge >= 2.6 ms after the last one: real radio pause */
#define SCHED_FIFO      1

struct task_struct;
struct k_sched_param { int sched_priority; };
extern struct task_struct *kthread_create_on_node(int (*fn)(void *data), void *data, int node,
                                                  const char namefmt[], ...);
extern int wake_up_process(struct task_struct *p);
extern int kthread_stop(struct task_struct *k);
extern int kthread_should_stop(void);
extern int sched_setscheduler(struct task_struct *p, int policy, const struct k_sched_param *param);
extern void usleep_range(unsigned long min, unsigned long max);

static int16_t g_fm_ring[FM_RING_SLOTS][FM_SLOT_SAMPLES];
static volatile uint32_t g_fm_wr_seq;            /* slots published so far */
static volatile uint32_t g_fm_discont;           /* producer resyncs (stream discontinuities) */
static volatile uint32_t g_fm_missed;            /* slots lost (late wake-ups) */
static volatile uint32_t g_fm_overruns;          /* reader lapped by the producer */
static volatile unsigned long long g_fm_last_read_ns;
static volatile unsigned long long g_fm_last_edge_ns; /* last time a new radio slot was seen */
/* Diagnostics, printed every 30 s while streaming: time between detected slot edges and how late
 * the producer noticed each edge (poll/wake latency), plus resync causes. */
static uint32_t g_st_edge_hist[6];  /* <0.8, 0.8-1.2, 1.2-1.8, 1.8-2.5, 2.5-5, >=5 ms */
static uint32_t g_st_late_hist[4];  /* noticed <100 us, <300 us, <1 ms, >=1 ms after expected */
static uint32_t g_st_gap_resync, g_st_sync_fail, g_st_published, g_st_fill;
static struct task_struct *g_fm_task;

static inline void dmb_ish(void)
{
    __asm__ volatile("dmb ish" : : : "memory");
}

static inline int fm_readers_active(void)
{
    return sched_clock() - g_fm_last_read_ns < FM_IDLE_NS;
}

static void sleep_ns(uint32_t ns)
{
    uint32_t us = ns / 1000U;
    if (us < 20U)
        us = 20U;
    usleep_range(us, us + 30U);
}

/* Wait for the DMA to enter any slot; returns the slot index or -1 (stop / idle). */
static int fm_sync_edge(uint8_t *slot_ptr[IQ_NUM_SLOTS], uint32_t saved[IQ_NUM_SLOTS][8])
{
    unsigned long long deadline = sched_clock() + 15000000ULL;
    uint32_t s;

    for (s = 0; s < IQ_NUM_SLOTS; s++)
        slot_head_snapshot(slot_ptr[s], saved[s]);
    while (!kthread_should_stop() && sched_clock() < deadline) {
        for (s = 0; s < IQ_NUM_SLOTS; s++)
            if (slot_head_changed(slot_ptr[s], saved[s]))
                return (int)s;
        usleep_range(40, 60);
    }
    return -1;
}

static inline void note_edge(unsigned long long now)
{
    g_fm_last_edge_ns = now;
}

#ifdef FM_TOUCH
static volatile uint32_t g_touch_sink;

/* Pull every cache line of the slot in before the demod, so its SRAM cost is timed on its own. */
static __attribute__((noinline)) uint32_t touch_slot(const uint8_t *src)
{
    const volatile uint32_t *p = (const volatile uint32_t *)src;
    uint32_t i, acc = 0;
    for (i = 0; i < IQ_SLOT_BYTES / 4U; i += 16U) /* 64-byte lines */
        acc += p[i];
    return acc;
}
#endif

static void fm_publish_slot(const uint8_t *src, struct fm_neon_state *st, int prev_valid, uint32_t tail_blank)
{
    int16_t *dst = g_fm_ring[g_fm_wr_seq & FM_RING_MASK];
    unsigned long long t0 = sched_clock(), t1;

    v7_flush_kern_dcache_area((void *)src, IQ_SLOT_BYTES);
    t1 = sched_clock();
    st_cost((uint32_t)(t1 - t0), &g_st_inv_sum, &g_st_inv_max);
#ifdef FM_TOUCH
    {
        g_touch_sink = touch_slot(src);
        t0 = t1;
        t1 = sched_clock();
        st_cost((uint32_t)(t1 - t0), &g_st_touch_sum, &g_st_touch_max);
    }
#endif
    if (!prev_valid)
        g_fm_discont++;
    g_st_squelch += fm_slot_demod(src, dst, st, !prev_valid, tail_blank);
    st_cost((uint32_t)(sched_clock() - t1), &g_st_dem_sum, &g_st_dem_max);
    g_st_n++;
    dmb_ish(); /* samples visible before the sequence number */
    g_fm_wr_seq++;
    g_st_published++;
}

static struct fm_neon_state g_fm_dem __attribute__((aligned(16)));

#ifdef FM_SCAN_TRIAL
static void fm_stats_maybe_print(void);
static void fm_publish_gap(uint32_t n);
#include "fm_follow_scan.h"
#endif

static void fm_stats_maybe_print(void)
{
    static unsigned long long t_last;
    unsigned long long now = sched_clock();
    if (now - t_last < 30000000000ULL)
        return;
    t_last = now;
    if (!g_st_published && !g_st_sync_fail)
        return;
    printk("analog_fm: 30s pub=%u fill=%u sq_ms=%u missed=%u discont=%u gap_resync=%u sync_fail=%u ovr=%u | "
           "edge ms <.8:%u .8-1.2:%u 1.2-1.8:%u 1.8-2.5:%u 2.5-5:%u >5:%u | "
           "late <.1:%u <.3:%u <1:%u >1:%u | slot us inv %u/%u touch %u/%u dem %u/%u (mean/max)\n",
           g_st_published, g_st_fill, g_st_squelch / FM_SLOT_SAMPLES, g_fm_missed, g_fm_discont,
           g_st_gap_resync, g_st_sync_fail,
           g_fm_overruns, g_st_edge_hist[0], g_st_edge_hist[1], g_st_edge_hist[2],
           g_st_edge_hist[3], g_st_edge_hist[4], g_st_edge_hist[5], g_st_late_hist[0],
           g_st_late_hist[1], g_st_late_hist[2], g_st_late_hist[3],
           g_st_n ? g_st_inv_sum / g_st_n : 0U, g_st_inv_max / 1000U,
           g_st_n ? g_st_touch_sum / g_st_n : 0U, g_st_touch_max / 1000U,
           g_st_n ? g_st_dem_sum / g_st_n : 0U, g_st_dem_max / 1000U);
#ifdef FM_SCAN_TRIAL
    printk("scan_grid: masks=%u,%u,%u,%u,%u,%u,%u deferred=%u merged=%u unconfirmed=%u\n",
           scan_masks[1], scan_masks[2], scan_masks[3], scan_masks[4],
           scan_masks[5], scan_masks[6], scan_masks[7],
           scan_deferred, scan_merged, scan_unconfirmed);
    for (unsigned i = 1; i < 8; i++)
        scan_masks[i] = 0;
    scan_deferred = scan_merged = scan_unconfirmed = 0;
#endif
    g_st_published = g_st_gap_resync = g_st_sync_fail = g_st_fill = g_st_squelch = 0;
    g_st_n = g_st_inv_sum = g_st_inv_max = g_st_touch_sum = g_st_touch_max = 0;
    g_st_dem_sum = g_st_dem_max = 0;
    g_fm_missed = g_fm_discont = g_fm_overruns = 0;
    {
        int i;
        for (i = 0; i < 6; i++)
            g_st_edge_hist[i] = 0;
        for (i = 0; i < 4; i++)
            g_st_late_hist[i] = 0;
    }
}

/* Publish n slots of gap filler (-32768, never produced by the demod: |atan2 Q14| <= 16384). */
static void fm_publish_gap(uint32_t n)
{
    while (n--) {
        fm_slot_gap(g_fm_ring[g_fm_wr_seq & FM_RING_MASK]);
        dmb_ish();
        g_fm_wr_seq++;
        g_st_fill++;
    }
}

static int fm_thread_fn(void *data)
{
    uint8_t *slot_ptr[IQ_NUM_SLOTS];
    uint32_t saved[IQ_NUM_SLOTS][8];
    uint32_t s;
    unsigned long long t_grid = 0; /* estimated time of the most recent DMA slot edge */
    (void)data;

    for (s = 0; s < IQ_NUM_SLOTS; s++)
        slot_ptr[s] = g_iq_map + IQ_DATA_OFF + s * IQ_SLOT_BYTES;

    while (!kthread_should_stop()) {
        int cur, prev_valid = 0;
        unsigned long long t_edge;

        if (!fm_readers_active()) {
            usleep_range(10000, 20000);
            continue;
        }
        cur = fm_sync_edge(slot_ptr, saved);
        if (cur < 0) {
            g_st_sync_fail++;
            continue;
        }
        t_edge = sched_clock();
        t_grid = t_edge;
        note_edge(t_edge);

#ifdef FM_SCAN_TRIAL
        fm_follow_scan(slot_ptr, saved, cur, t_grid);
        continue;
#endif
        /* Phase-locked: DMA is writing `cur`; when it enters cur+1, `cur` is complete and stays
         * intact for ~2 ms (until the DMA wraps around to it again). */
        while (!kthread_should_stop() && fm_readers_active()) {
            uint32_t next = ((uint32_t)cur + 1U) % IQ_NUM_SLOTS;
            uint32_t next2 = ((uint32_t)cur + 2U) % IQ_NUM_SLOTS;
            unsigned long long now = sched_clock();
            uint32_t since = (uint32_t)(now - t_grid);
            int ch1, ch2;

            fm_stats_maybe_print();

            if (now - t_edge > FM_GAP_NS) {
                g_st_gap_resync++;
                break; /* radio gap: resync */
            }
            if (since < FM_EDGE_LEAD_NS) {
                sleep_ns(FM_EDGE_LEAD_NS - since);
                continue;
            }
            ch1 = slot_head_changed(slot_ptr[next], saved[next]);
            ch2 = slot_head_changed(slot_ptr[next2], saved[next2]);
            if (!ch1 && !ch2) {
                if (since > 1300000U) {
                    /*
                     * Radio capture pause detected (no edge at 1.0 ms): `cur` is finished (with
                     * its ~150 us stale tail). Publish `cur` NOW before DMA restarts and possibly
                     * overwrites `cur` (when cur == 0), then wait for ANY of the 3 slots to start.
                     */
                    int restarted = -1;
                    uint32_t s_i;

                    fm_publish_slot(slot_ptr[cur], &g_fm_dem, prev_valid, FM_PAUSE_TAIL_BLANK);
                    prev_valid = 0;
                    for (s_i = 0; s_i < IQ_NUM_SLOTS; s_i++)
                        slot_head_snapshot(slot_ptr[s_i], saved[s_i]);

                    while (!kthread_should_stop() && fm_readers_active()) {
                        unsigned long long tn = sched_clock();
                        uint32_t dt = (uint32_t)(tn - t_grid);
                        if (dt > FM_GAP_NS)
                            break;
                        if (dt < FM_PAUSE_WAKE_NS) {
                            sleep_ns(FM_PAUSE_WAKE_NS - dt);
                            continue;
                        }
                        for (s_i = 0; s_i < IQ_NUM_SLOTS; s_i++) {
                            if (slot_head_changed(slot_ptr[s_i], saved[s_i])) {
                                restarted = (int)s_i;
                                break;
                            }
                        }
                        if (restarted >= 0) {
                            /* The restart edge is noticed 0..~0.9 ms AFTER it happened, never
                             * before: floor (+100 us for clock skew) instead of round-to-nearest. */
                            uint32_t fill = fm_pause_fill_slots(dt);
                            int b = dt < 800000U ? 0 : dt < 1200000U ? 1 : dt < 1800000U ? 2 :
                                    dt < 2500000U ? 3 : dt < 5000000U ? 4 : 5;
                            g_st_edge_hist[b]++;
                            g_st_late_hist[3]++;
                            t_edge = tn;
                            t_grid = tn;
                            note_edge(tn);
                            fm_publish_gap(fill);
                            cur = restarted;
                            break;
                        }
                        usleep_range(20, 40);
                    }
                    if (restarted < 0) {
                        g_st_gap_resync++;
                        break;
                    }
                    continue;
                }
                usleep_range(20, 40);
                continue;
            }
            {
                unsigned long long tn = sched_clock();
                uint32_t dt = (uint32_t)(tn - t_grid);       /* since the last (estimated) edge */
                uint32_t k = ch2 ? 2U : 1U;                  /* slots the DMA advanced */
                int b = dt < 800000U ? 0 : dt < 1200000U ? 1 : dt < 1800000U ? 2 :
                        dt < 2500000U ? 3 : dt < 5000000U ? 4 : 5;
                uint32_t late = dt > 1000000U ? dt - 1000000U : 0;
                g_st_edge_hist[b]++;
                g_st_late_hist[late < 100000U ? 0 : late < 300000U ? 1 : late < 1000000U ? 2 : 3]++;
                t_edge = tn;
                note_edge(tn);

                if (dt < FM_PAUSE_MIN_NS) {
                    /*
                     * Normal cadence. A wake-up up to ~1.6 ms late is just scheduler jitter: the
                     * DMA advanced `k` slots and there is NO missing signal. (The old
                     * round(dt/1ms) > k test turned every >500 us late wake-up into a fake 1 ms
                     * radio pause: 15.7 NTSC lines of phase jump -> HSYNC relock.)
                     * Track the edge grid: we can never notice an edge before it happened.
                     */
                    unsigned long long pred = t_grid + (unsigned long long)k * 1000000ULL;
                    if (tn < pred)
                        t_grid = tn;
                    else if (tn - pred < 250000ULL)
                        t_grid = pred + ((tn - pred) >> 2);
                    else
                        t_grid = pred;
                    fm_publish_slot(slot_ptr[cur], &g_fm_dem, prev_valid, 0U);
                    prev_valid = 1;
                    if (k == 2U) {
                        g_fm_missed++;
                        fm_publish_slot(slot_ptr[next], &g_fm_dem, 1, 0U);
                    }
                } else {
                    /*
                     * Radio capture pause (measured on the Goggles V2: 3 ms every ~20 ms, after
                     * which the DMA restarts at slot 0). The hardware stops writing `cur` ~150 us
                     * before the end of the slot, leaving 3 ms-old stale IQ (-30 sample phase shift)
                     * in its tail: blank the tail with CVBS_GAP_SAMPLE so cvbs_decoder never relocks
                     * to the stale phase, then fill the missing time with CVBS_GAP_SAMPLE.
                     */
                    fm_publish_slot(slot_ptr[cur], &g_fm_dem, prev_valid, FM_PAUSE_TAIL_BLANK);
                    fm_publish_gap(fm_pause_fill_slots(dt));
                    prev_valid = 0;
                    t_grid = tn;
                }
                cur = (int)((uint32_t)(cur + (int)k) % IQ_NUM_SLOTS);
            }
        }
    }
    return 0;
}

/*
 * /dev/analog_fm read(): continuous int16 FM stream (30.72 / FM_DECIM Msps). Each open file keeps
 * its own position in f_pos (virtual: ((seq + 1) << 14) | byte offset within the slot).
 * Blocks (polling) until at least one new slot is available, then returns everything available
 * up to `count`. First read starts at the newest slot. If the reader falls more than
 * FM_RING_SLOTS - 4 slots behind, it jumps to the newest slot (counted in g_fm_overruns).
 */
static long analog_fm_read(void *filp, char *user_buf, size_t count, long long *ppos)
{
    uint32_t seq, off, wr, done = 0;
    unsigned long long t0;
    (void)filp;

    if (!g_iq_map || !g_fm_task)
        return -ENODEV;
    if (!ppos || count == 0)
        return -EINVAL;

    /* Sentinel pread64 queries (analog_fm_abi.h): one uint32_t, never stream data. */
    if (*ppos == ANALOG_FM_INFO_OFFSET || *ppos == ANALOG_FM_RING_OFFSET || *ppos == ANALOG_FM_IDLE_OFFSET) {
        uint32_t v;
        unsigned long dacr, rem;
        if (count < sizeof(v))
            return -EINVAL;
        if (*ppos == ANALOG_FM_INFO_OFFSET) {
            v = FM_SLOT_SAMPLES * 1000U;
        } else if (*ppos == ANALOG_FM_RING_OFFSET) {
            v = IQ_RING_HZ;
        } else {
            unsigned long long idle = sched_clock() - g_fm_last_edge_ns;
            v = (idle >> 10) > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)(idle >> 10); /* ~us, no 64-bit div */
        }
        dacr = uaccess_save_and_enable();
        rem = arm_copy_to_user(user_buf, (const uint8_t *)&v, sizeof(v));
        uaccess_restore(dacr);
        return rem ? -EFAULT : (long)sizeof(v);
    }

    g_fm_last_read_ns = sched_clock();
    wr = g_fm_wr_seq;
    if (*ppos <= 0) {
        seq = wr;
        off = 0;
    } else {
        seq = (uint32_t)((unsigned long long)*ppos >> FM_POS_SHIFT) - 1U;
        off = (uint32_t)*ppos & ((1U << FM_POS_SHIFT) - 1U);
        if (off >= FM_SLOT_BYTES)
            off = 0;
    }

    /* Wait (up to 100 ms) for data; the producer may need to wake from idle and resync. */
    t0 = sched_clock();
    while ((int32_t)(g_fm_wr_seq - seq) <= 0) {
        if (sched_clock() - t0 > 100000000ULL)
            return -EAGAIN;
        usleep_range(250, 500);
        g_fm_last_read_ns = sched_clock();
    }
    dmb_ish();
    wr = g_fm_wr_seq;
    if (wr - seq > FM_RING_SLOTS - 4U) {
        g_fm_overruns++;
        seq = wr - 1U;
        off = 0;
    }

    while (done < count && (int32_t)(wr - seq) > 0) {
        uint32_t n = FM_SLOT_BYTES - off;
        unsigned long dacr, rem;

        if (n > count - done)
            n = (uint32_t)(count - done);
        dacr = uaccess_save_and_enable();
        rem = arm_copy_to_user(user_buf + done,
                               (const uint8_t *)g_fm_ring[seq & FM_RING_MASK] + off, n);
        uaccess_restore(dacr);
        if (rem != 0)
            return done ? (long)done : -EFAULT;
        done += n;
        off += n;
        if (off == FM_SLOT_BYTES) {
            off = 0;
            seq++;
        }
    }

    /* If the producer lapped us during the copy, the data may be torn: skip ahead next time. */
    dmb_ish();
    if (g_fm_wr_seq - seq > FM_RING_SLOTS - 2U)
        g_fm_overruns++;

    *ppos = (long long)((((unsigned long long)seq + 1ULL) << FM_POS_SHIFT) | off);
    return (long)done;
}

static const struct k_file_operations analog_iq_fops = {
    .owner = &__this_module,
    .read = analog_iq_read,
};

static struct k_miscdevice analog_iq_misc = {
    .minor = MISC_DYNAMIC_MINOR,
    .name = "analog_iq",
    .fops = &analog_iq_fops,
};

static const struct k_file_operations analog_fm_fops = {
    .owner = &__this_module,
    .read = analog_fm_read,
};

static struct k_miscdevice analog_fm_misc = {
    .minor = MISC_DYNAMIC_MINOR,
    .name = "analog_fm",
    .fops = &analog_fm_fops,
};

int init_module(void)
{
    int ret;
    g_iq_map = (uint8_t *)ioremap_cache(IQ_MAP_BASE, IQ_MAP_SIZE);
    if (!g_iq_map) {
        printk("analog_dma: ioremap_cache(0x%08lx) failed\n", IQ_MAP_BASE);
        return -ENODEV;
    }
    ret = misc_register(&analog_iq_misc);
    if (ret != 0) {
        printk("analog_dma: misc_register(/dev/analog_iq) failed: %d\n", ret);
        iounmap(g_iq_map);
        g_iq_map = NULL;
        return ret;
    }
    ret = misc_register(&analog_fm_misc);
    if (ret != 0) {
        printk("analog_dma: misc_register(/dev/analog_fm) failed: %d\n", ret);
        misc_deregister(&analog_iq_misc);
        iounmap(g_iq_map);
        g_iq_map = NULL;
        return ret;
    }
    g_fm_task = kthread_create_on_node(fm_thread_fn, NULL, -1, "analog_fm");
    if ((unsigned long)g_fm_task >= (unsigned long)-4095L) {
        printk("analog_dma: kthread_create(analog_fm) failed\n");
        g_fm_task = NULL;
    } else {
        struct k_sched_param sp = { FM_THREAD_PRIO };
        sched_setscheduler(g_fm_task, SCHED_FIFO, &sp);
        wake_up_process(g_fm_task);
    }
    printk("analog_dma: /dev/analog_iq + /dev/analog_fm ready (0x%08lx, ring %u Hz 3x1ms=%u B, "
           "fm %u Hz, fm ring %u ms, kthread %s)\n",
           IQ_MAP_BASE + IQ_DATA_OFF, IQ_RING_HZ, IQ_DATA_BYTES, FM_SLOT_SAMPLES * 1000U, FM_RING_SLOTS,
           g_fm_task ? "ok" : "FAILED");
    return 0;
}

void cleanup_module(void)
{
    misc_deregister(&analog_fm_misc);
    if (g_fm_task) {
        kthread_stop(g_fm_task);
        g_fm_task = NULL;
    }
    printk("analog_dma: fm slots=%u discont=%u missed=%u overruns=%u\n",
           g_fm_wr_seq, g_fm_discont, g_fm_missed, g_fm_overruns);
    misc_deregister(&analog_iq_misc);
    if (g_iq_map) {
        iounmap(g_iq_map);
        g_iq_map = NULL;
    }
    printk("analog_dma: unloaded\n");
}

__attribute__((section(".gnu.linkonce.this_module"), used))
struct kernel_module_stub __this_module = {
    .name = "analog_dma",
    .init = init_module,
    .exit = cleanup_module,
};

__attribute__((section(".modinfo"), used))
static const char modinfo_license[] = "license=GPL";
__attribute__((section(".modinfo"), used))
static const char modinfo_depends[] = "depends=";
__attribute__((section(".modinfo"), used))
static const char modinfo_vermagic[] =
    "vermagic=4.9.130-rt125-647248-g7084ccf23c3c SMP preempt mod_unload ARMv7 p2v8 ";
