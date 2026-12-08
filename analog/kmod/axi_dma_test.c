/*
 * axi_dma_test.c: one-shot probe for copying the baseband IQ SRAM to DDR with the SoC's
 * dw_axi_dmac (snps,axi-dma @ 0xF040C000) through the Linux dmaengine memcpy API.
 *
 * Built like analog_dma.ko (no kernel headers): struct offsets that are not stable ABI are
 * located at runtime by scanning for the driver's own function pointers (kallsyms_lookup_name).
 * init_module() runs the test, prints the results and returns -EAGAIN so the module never stays
 * loaded:  insmod axi_dma_test.ko ; dmesg | grep axi_dma_test
 *
 * Compares a DMA copy of a static SRAM region (only meaningful while the radio is NOT in analog
 * capture mode: then 0x6000..0x5A000 of the ring is stale and constant) against a CPU read,
 * then benchmarks 1/2/3 channels and the CPU cost of reading the copy vs the SRAM.
 *
 * Findings on the Goggles V2 (2026-12-08):
 *   - LPAE off (32-bit dma_addr_t); __dma_request_channel(MEMCPY) gives dma0chan2/3/4.
 *   - struct dma_device is the stock 4.9 layout: issue_pending = prep_memcpy + 76,
 *     tx_status = +72, terminate_all = +64; tx_submit at +16 in the descriptor.
 *     (kallsyms_lookup_name("dwc_issue_pending") etc. resolve to another dw driver: same names.)
 *   - DMA SRAM -> DDR copy is bit-exact. Throughput 91 MB/s on one channel, ~134 MB/s ceiling
 *     with 2 or 3 channels -> 0.91 ms per 1 ms slot (92 % of the budget, no margin).
 *   - CPU invalidate+read of 120 KiB: 216 us from the SRAM vs 132 us from the DDR copy, so the DMA
 *     would save only ~8 % CPU. Not integrated into analog_fm: the kthread cost is dominated by
 *     the demod math (~34 %), not by the SRAM reads.
 */
#include <stddef.h>
#include <stdint.h>

extern void *ioremap_cache(unsigned long phys_addr, size_t size);
extern void iounmap(volatile void *addr);
extern void v7_flush_kern_dcache_area(void *addr, size_t size);
extern unsigned long long sched_clock(void);
extern int printk(const char *fmt, ...);
extern unsigned long kallsyms_lookup_name(const char *name);
extern void *__dma_request_channel(const unsigned long *mask, void *filter_fn, void *filter_param);
extern void dma_release_channel(void *chan);
extern unsigned long __get_free_pages(unsigned int gfp_mask, unsigned int order);
extern void free_pages(unsigned long addr, unsigned int order);

#define IQ_MAP_BASE   0xFAD76000UL
#define IQ_MAP_SIZE   0x0005B000UL
#define IQ_DATA_OFF   0x00000780UL
#define TEST_OFF      0x00020000UL /* static region when not in analog capture mode */
#define TEST_LEN      0x0001E000UL /* 122,880 B = one 1 ms slot */
#define BUF_ORDER     5U           /* 128 KiB */
#define GFP_KERNEL_49 0x024000C0U  /* __GFP_RECLAIM | __GFP_IO | __GFP_FS (Linux 4.9) */
#define PAGE_OFFSET_  0xC0000000UL /* _text c0008000 <-> Kernel code 0x00008000 in /proc/iomem */
#define PHYS_OFFSET_  0x00000000UL
#define DMA_PREP_INTERRUPT 1UL
#define DMA_CTRL_ACK       2UL

typedef void *(*prep32_fn)(void *chan, uint32_t dst, uint32_t src, size_t len, unsigned long fl);
typedef void *(*prep64_fn)(void *chan, uint64_t dst, uint64_t src, size_t len, unsigned long fl);
typedef int (*submit_fn)(void *desc);
typedef void (*issue_fn)(void *chan);
typedef int (*status_fn)(void *chan, int cookie, void *state);

struct __attribute__((aligned(64))) kernel_module_stub {
    uint8_t pad0[0x0C];
    char name[0xE8 - 0x0C];
    int (*init)(void);
    uint8_t pad1[0x1EC - 0xEC];
    void (*exit)(void);
    uint8_t pad2[0x200 - 0x1F0];
};

static int find_ptr(void *base, unsigned long val, int words)
{
    unsigned long *p = (unsigned long *)base;
    int i;
    for (i = 0; i < words; i++)
        if (p[i] == val)
            return i * 4;
    return -1;
}

static int run_test(void)
{
    unsigned long mask[1] = { 1UL << 0 /* DMA_MEMCPY */ };
    unsigned long a_prep = kallsyms_lookup_name("dwc_axi_prep_dma_memcpy");
    /* dwc_issue_pending / dwc_tx_status / dwc_tx_submit names are shared with another dw driver,
     * so those are located by the standard Linux 4.9 struct layout relative to prep_memcpy and
     * validated to point into the dw_axi_dmac text (around prep_memcpy). */
    unsigned long a_issue = 0, a_status = 0, a_submit = 0;
    uint32_t ttbcr;
    int lpae, o_prep, o_issue, o_status, o_submit, cookie, st = -1, mism = 0, first_bad = -1;
    void *chan, *dev, *desc;
    unsigned long buf;
    uint8_t *map;
    uint32_t dst_phys, src_phys, i;
    unsigned long long t0, t1, t2;

    __asm__ volatile("mrc p15, 0, %0, c2, c0, 2" : "=r"(ttbcr));
    lpae = (ttbcr >> 31) & 1;
    printk("axi_dma_test: TTBCR=0x%08x LPAE=%d prep=%08lx\n", ttbcr, lpae, a_prep);
    if (!a_prep)
        return -1;

    chan = __dma_request_channel(mask, NULL, NULL);
    if (!chan || (unsigned long)chan >= (unsigned long)-4095L) {
        printk("axi_dma_test: no memcpy channel (%p)\n", chan);
        return -2;
    }
    dev = *(void **)chan; /* struct dma_chan: first member is struct dma_device *device */
    o_prep = find_ptr(dev, a_prep, 160);
    o_issue = o_prep + 76;  /* device_issue_pending */
    o_status = o_prep + 72; /* device_tx_status */
    if (o_prep >= 0) {
        a_issue = *(unsigned long *)((uint8_t *)dev + o_issue);
        a_status = *(unsigned long *)((uint8_t *)dev + o_status);
        if (a_issue - (a_prep - 0x4000UL) > 0x8000UL || a_status - (a_prep - 0x4000UL) > 0x8000UL)
            o_prep = -1; /* layout not as expected */
    }
    printk("axi_dma_test: chan=%p dev=%p off prep=%d issue=%d status=%d chan_id=%d\n", chan, dev,
           o_prep, o_issue, o_status, ((int *)chan)[3]);
    if (o_prep >= 0) {
        unsigned long *w = (unsigned long *)((uint8_t *)dev + o_prep - 8);
        for (i = 0; i < 24; i += 4)
            printk("axi_dma_test: dev[prep%+d] %08lx %08lx %08lx %08lx\n", (int)(i * 4) - 8,
                   w[i], w[i + 1], w[i + 2], w[i + 3]);
    }
    if (o_prep < 0 || o_issue < 0 || o_status < 0)
        goto out_chan;

    buf = __get_free_pages(GFP_KERNEL_49, BUF_ORDER);
    if (!buf) {
        printk("axi_dma_test: no 128 KiB buffer\n");
        goto out_chan;
    }
    map = (uint8_t *)ioremap_cache(IQ_MAP_BASE, IQ_MAP_SIZE);
    if (!map)
        goto out_buf;

    for (i = 0; i < TEST_LEN; i++)
        ((uint8_t *)buf)[i] = 0xA5;
    v7_flush_kern_dcache_area((void *)buf, TEST_LEN); /* write back the pattern, drop lines */

    dst_phys = (uint32_t)(buf - PAGE_OFFSET_ + PHYS_OFFSET_);
    src_phys = (uint32_t)(IQ_MAP_BASE + IQ_DATA_OFF + TEST_OFF);

    t0 = sched_clock();
    if (lpae)
        desc = ((prep64_fn)(*(unsigned long *)((uint8_t *)dev + o_prep)))(
            chan, dst_phys, src_phys, TEST_LEN, DMA_PREP_INTERRUPT | DMA_CTRL_ACK);
    else
        desc = ((prep32_fn)(*(unsigned long *)((uint8_t *)dev + o_prep)))(
            chan, dst_phys, src_phys, TEST_LEN, DMA_PREP_INTERRUPT | DMA_CTRL_ACK);
    if (!desc) {
        printk("axi_dma_test: prep_memcpy returned NULL\n");
        goto out_map;
    }
    o_submit = 16; /* cookie, flags, phys, chan, tx_submit */
    a_submit = *(unsigned long *)((uint8_t *)desc + o_submit);
    if (a_submit - (a_prep - 0x4000UL) > 0x8000UL)
        o_submit = -1;
    printk("axi_dma_test: desc=%p tx_submit off=%d\n", desc, o_submit);
    if (o_submit < 0)
        goto out_map;
    cookie = ((submit_fn)(*(unsigned long *)((uint8_t *)desc + o_submit)))(desc);
    ((issue_fn)(*(unsigned long *)((uint8_t *)dev + o_issue)))(chan);
    t1 = sched_clock();
    while (sched_clock() - t1 < 20000000ULL) {
        st = ((status_fn)(*(unsigned long *)((uint8_t *)dev + o_status)))(chan, cookie, NULL);
        if (st == 0 || st == 3)
            break;
    }
    t2 = sched_clock();
    if (st != 0) {
        /* Not finished: stop the channel and leak the buffer rather than let the DMA write into
         * freed pages. */
        int o_term = o_prep + 64; /* device_terminate_all */
        if (o_term >= 0)
            ((int (*)(void *))(*(unsigned long *)((uint8_t *)dev + o_term)))(chan);
        printk("axi_dma_test: DMA not complete (status=%d), terminated (off %d), buffer leaked\n",
               st, o_term);
        iounmap(map);
        dma_release_channel(chan);
        return -3;
    }

    v7_flush_kern_dcache_area((void *)buf, TEST_LEN);
    v7_flush_kern_dcache_area(map + IQ_DATA_OFF + TEST_OFF, TEST_LEN);
    for (i = 0; i < TEST_LEN; i++) {
        if (((uint8_t *)buf)[i] != map[IQ_DATA_OFF + TEST_OFF + i]) {
            if (first_bad < 0)
                first_bad = (int)i;
            mism++;
        }
    }
    printk("axi_dma_test: cookie=%d status=%d prep+submit=%u us dma=%u us (%u MB/s) "
           "mismatch=%d first_bad=%d buf[0..3]=%02x%02x%02x%02x sram=%02x%02x%02x%02x\n",
           cookie, st, (uint32_t)(t1 - t0) / 1000U, (uint32_t)(t2 - t1) / 1000U,
           (uint32_t)(t2 - t1) ? (uint32_t)((uint64_t)TEST_LEN * 1000ULL / (uint32_t)(t2 - t1)) : 0,
           mism, first_bad, ((uint8_t *)buf)[0], ((uint8_t *)buf)[1], ((uint8_t *)buf)[2],
           ((uint8_t *)buf)[3], map[IQ_DATA_OFF + TEST_OFF], map[IQ_DATA_OFF + TEST_OFF + 1],
           map[IQ_DATA_OFF + TEST_OFF + 2], map[IQ_DATA_OFF + TEST_OFF + 3]);

out_map:
    iounmap(map);
out_buf:
    free_pages(buf, BUF_ORDER);
out_chan:
    dma_release_channel(chan);
    return 0;
}

/* ---- throughput benchmark: sizes and 2 channels in parallel ---- */
static int g_o_prep;

static void *dma_start(void *chan, uint32_t dst, uint32_t src, uint32_t len, int *cookie)
{
    void *dev = *(void **)chan;
    void *desc = ((prep32_fn)(*(unsigned long *)((uint8_t *)dev + g_o_prep)))(
        chan, dst, src, len, DMA_PREP_INTERRUPT | DMA_CTRL_ACK);
    if (!desc)
        return NULL;
    *cookie = ((submit_fn)(*(unsigned long *)((uint8_t *)desc + 16)))(desc);
    ((issue_fn)(*(unsigned long *)((uint8_t *)dev + g_o_prep + 76)))(chan);
    return desc;
}

static int dma_done(void *chan, int cookie)
{
    void *dev = *(void **)chan;
    return ((status_fn)(*(unsigned long *)((uint8_t *)dev + g_o_prep + 72)))(chan, cookie, NULL);
}

static void dma_stop(void *chan)
{
    void *dev = *(void **)chan;
    ((int (*)(void *))(*(unsigned long *)((uint8_t *)dev + g_o_prep + 64)))(chan);
}

static void bench(void)
{
    unsigned long mask[1] = { 1UL };
    unsigned long a_prep = kallsyms_lookup_name("dwc_axi_prep_dma_memcpy");
    void *c1 = __dma_request_channel(mask, NULL, NULL);
    void *c2 = __dma_request_channel(mask, NULL, NULL);
    unsigned long buf = __get_free_pages(GFP_KERNEL_49, BUF_ORDER);
    static const uint32_t sizes[4] = { 4096, 16384, 61440, 122880 };
    uint32_t dst, src = (uint32_t)(IQ_MAP_BASE + IQ_DATA_OFF + TEST_OFF), k;
    int leak = 0;

    if (!c1 || (unsigned long)c1 >= (unsigned long)-4095L || !buf || !a_prep) {
        printk("axi_dma_test: bench setup failed\n");
        goto out;
    }
    g_o_prep = find_ptr(*(void **)c1, a_prep, 160);
    if (g_o_prep < 0)
        goto out;
    dst = (uint32_t)(buf - PAGE_OFFSET_ + PHYS_OFFSET_);
    for (k = 0; k < 4; k++) {
        int ck = 0, st = -1, rep;
        uint32_t best = 0xffffffffU;
        uint32_t best_data = 0xffffffffU;
        for (rep = 0; rep < 5; rep++) {
            volatile uint32_t *tail = (volatile uint32_t *)(buf + sizes[k] - 32);
            unsigned long long t0, t, td = 0;
            int j;
            for (j = 0; j < 8; j++)
                tail[j] = 0xDEADBEEFU;
            v7_flush_kern_dcache_area((void *)buf, sizes[k]);
            t0 = sched_clock();
            if (!dma_start(c1, dst, src, sizes[k], &ck))
                break;
            /* data-complete: the last 32 B (written last) no longer hold the sentinel */
            while (sched_clock() - t0 < 20000000ULL) {
                int same = 1;
                v7_flush_kern_dcache_area((void *)tail, 32);
                for (j = 0; j < 8; j++)
                    if (tail[j] != 0xDEADBEEFU)
                        same = 0;
                if (!same) {
                    td = sched_clock() - t0;
                    break;
                }
            }
            while ((st = dma_done(c1, ck)) != 0 && sched_clock() - t0 < 20000000ULL) {}
            t = sched_clock() - t0;
            if (td && (uint32_t)td < best_data)
                best_data = (uint32_t)td;
            if (st != 0) {
                dma_stop(c1);
                leak = 1;
                break;
            }
            if ((uint32_t)t < best)
                best = (uint32_t)t;
        }
        printk("axi_dma_test: 1ch %6u B status %5u us | data %4u us = %3u MB/s\n", sizes[k],
               best / 1000U, best_data / 1000U, sizes[k] / (best_data / 1000U + 1U));
        if (leak)
            goto out;
    }
    if (c2 && (unsigned long)c2 < (unsigned long)-4095L) {
        int rep;
        uint32_t best = 0xffffffffU;
        for (rep = 0; rep < 5; rep++) {
            int k1 = 0, k2 = 0, s1 = -1, s2 = -1;
            unsigned long long t0 = sched_clock(), t;
            dma_start(c1, dst, src, 61440, &k1);
            dma_start(c2, dst + 61440, src + 61440, 61440, &k2);
            while (sched_clock() - t0 < 20000000ULL) {
                s1 = dma_done(c1, k1);
                s2 = dma_done(c2, k2);
                if (s1 == 0 && s2 == 0)
                    break;
            }
            t = sched_clock() - t0;
            if (s1 != 0 || s2 != 0) {
                dma_stop(c1);
                dma_stop(c2);
                leak = 1;
                break;
            }
            if ((uint32_t)t < best)
                best = (uint32_t)t;
        }
        printk("axi_dma_test: 2ch 2x61440 B best %5u us = %3u MB/s chan2_id=%d\n", best / 1000U,
               best ? 122880U / (best / 1000U + 1U) : 0, ((int *)c2)[3]);
    }
    /* 3 channels x 40960 B */
    {
        void *c3 = __dma_request_channel(mask, NULL, NULL);
        if (c3 && (unsigned long)c3 < (unsigned long)-4095L && !leak) {
            int rep;
            uint32_t best = 0xffffffffU;
            for (rep = 0; rep < 5; rep++) {
                int k1 = 0, k2 = 0, k3 = 0, s1 = -1, s2 = -1, s3 = -1;
                unsigned long long t0 = sched_clock(), t;
                dma_start(c1, dst, src, 40960, &k1);
                dma_start(c2, dst + 40960, src + 40960, 40960, &k2);
                dma_start(c3, dst + 81920, src + 81920, 40960, &k3);
                while (sched_clock() - t0 < 20000000ULL) {
                    s1 = dma_done(c1, k1);
                    s2 = dma_done(c2, k2);
                    s3 = dma_done(c3, k3);
                    if (s1 == 0 && s2 == 0 && s3 == 0)
                        break;
                }
                t = sched_clock() - t0;
                if (s1 || s2 || s3) {
                    dma_stop(c1);
                    dma_stop(c2);
                    dma_stop(c3);
                    leak = 1;
                    break;
                }
                if ((uint32_t)t < best)
                    best = (uint32_t)t;
            }
            printk("axi_dma_test: 3ch 3x40960 B best %5u us = %3u MB/s\n", best / 1000U,
                   122880U / (best / 1000U + 1U));
        }
        if (c3 && (unsigned long)c3 < (unsigned long)-4095L)
            dma_release_channel(c3);
    }
    /* CPU read cost: 122,880 B from the DDR copy vs straight from the SRAM (both invalidated) */
    if (!leak) {
        uint8_t *map = (uint8_t *)ioremap_cache(IQ_MAP_BASE, IQ_MAP_SIZE);
        if (map) {
            const uint32_t *pd = (const uint32_t *)buf;
            const uint32_t *ps = (const uint32_t *)(map + IQ_DATA_OFF + TEST_OFF);
            uint32_t acc = 0, j, td, ts;
            unsigned long long t0 = sched_clock();
            v7_flush_kern_dcache_area((void *)buf, 122880);
            for (j = 0; j < 122880 / 4; j++)
                acc += pd[j];
            td = (uint32_t)(sched_clock() - t0);
            t0 = sched_clock();
            v7_flush_kern_dcache_area((void *)ps, 122880);
            for (j = 0; j < 122880 / 4; j++)
                acc += ps[j];
            ts = (uint32_t)(sched_clock() - t0);
            printk("axi_dma_test: CPU inv+read 120 KiB: DDR %u us, SRAM %u us (acc %08x)\n",
                   td / 1000U, ts / 1000U, acc);
            iounmap(map);
        }
    }
out:
    if (buf && !leak)
        free_pages(buf, BUF_ORDER);
    if (c2 && (unsigned long)c2 < (unsigned long)-4095L)
        dma_release_channel(c2);
    if (c1 && (unsigned long)c1 < (unsigned long)-4095L)
        dma_release_channel(c1);
}

int init_module(void)
{
    run_test();
    bench();
    return -11; /* -EAGAIN: never stay loaded */
}

void cleanup_module(void)
{
}

extern struct kernel_module_stub __this_module;
__attribute__((section(".gnu.linkonce.this_module"), used))
struct kernel_module_stub __this_module = {
    .name = "axi_dma_test",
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
