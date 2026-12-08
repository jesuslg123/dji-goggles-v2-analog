/*
 * analog_dma.c: Read-only Linux 4.9.130 kernel benchmark on baseband SRAM 0xFAD76000.
 *
 * Tests fresh-data throughput (verifying checksums change between reads!) of:
 *   1. ioremap()       (Device / Strongly-Ordered)
 *   2. ioremap_wc()    (Write-Combine / Normal Non-Cacheable -> AXI bursts)
 *   3. ioremap_cache() + v7_flush_kern_dcache_area() (Normal Cacheable + explicit L1/L2 inv)
 *
 * Zero radio firmware changes; 100% read-only on 0xFAD76000 (safe sdrs_log region).
 */
#include <stddef.h>
#include <stdint.h>

extern void *ioremap(unsigned long phys_addr, size_t size);
extern void *ioremap_wc(unsigned long phys_addr, size_t size);
extern void *ioremap_cache(unsigned long phys_addr, size_t size);
extern void iounmap(volatile void *addr);
extern void v7_flush_kern_dcache_area(void *addr, size_t size);
extern uint64_t sched_clock(void);
extern int printk(const char *fmt, ...);
extern void *memcpy(void *dst, const void *src, size_t n);

#define TEST_PHYS_ADDR 0xFAD76000UL
#define TEST_CHUNK     (256U * 1024U) /* 256 KB (> L1 cache) */
#define TEST_ITERS     16U            /* 4 MB total */

static uint8_t dst_buf[TEST_CHUNK];

static void bench_mapping(const char *label, void *(*map_fn)(unsigned long, size_t), int do_flush)
{
    void *va = map_fn(TEST_PHYS_ADDR, TEST_CHUNK);
    uint64_t t0, t1;
    uint32_t dt_us, i, mbps_x10;
    uint32_t sum0 = 0, sum1 = 0;

    if (!va) {
        printk("analog_dma: %s(0x%08lx) failed\n", label, TEST_PHYS_ADDR);
        return;
    }

    t0 = sched_clock();
    for (i = 0; i < TEST_ITERS; i++) {
        uint32_t s;
        if (do_flush)
            v7_flush_kern_dcache_area(va, TEST_CHUNK);
        memcpy(dst_buf, va, TEST_CHUNK);
        __asm__ volatile("" : : "r"(dst_buf) : "memory");
        /* Sample from +0x800 (inside live IQ 0xFAD76780+) */
        s = *(const uint32_t *)(dst_buf + 0x800) ^ *(const uint32_t *)(dst_buf + 0x10000) ^
            *(const uint32_t *)(dst_buf + 0x20000);
        if (i == 0)
            sum0 = s;
        else if (i == TEST_ITERS - 1)
            sum1 = s;
    }
    t1 = sched_clock();
    iounmap(va);

    dt_us = (uint32_t)((t1 - t0) >> 10);
    if (dt_us == 0)
        dt_us = 1;
    /* 4,194,304 bytes * 10 = 41,943,040 */
    mbps_x10 = (41943040U / dt_us) * 1024U / 1000U;
    printk("analog_dma: %-18s -> %u.%u MB/s (%u us for 4MB, fresh=%d, s0=%08x s1=%08x)\n",
           label, mbps_x10 / 10U, mbps_x10 % 10U, dt_us, (sum0 != sum1), sum0, sum1);
}

int init_module(void)
{
    printk("analog_dma: fresh-IQ benchmark 0x%08lx (256 KB x 16 = 4 MB)\n", TEST_PHYS_ADDR);
    bench_mapping("ioremap", ioremap, 0);
    bench_mapping("ioremap_wc", ioremap_wc, 0);
    bench_mapping("ioremap_cache+inv", ioremap_cache, 1);
    return 0;
}

void cleanup_module(void)
{
    printk("analog_dma: unloaded\n");
}

struct __attribute__((aligned(64))) kernel_module_stub {
    uint8_t pad0[0x0C];
    char name[0xE8 - 0x0C];
    int (*init)(void);
    uint8_t pad1[0x1EC - 0xEC];
    void (*exit)(void);
    uint8_t pad2[0x200 - 0x1F0];
};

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
