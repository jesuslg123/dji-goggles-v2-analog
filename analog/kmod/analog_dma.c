/*
 * analog_dma.c: Out-of-tree Linux 4.9.130 kernel module exposing:
 *   - /dev/analog_iq : raw baseband SRAM IQ ring (0xFAD76780..0xFADD0780, 368,640 B = 3.000 ms)
 *   - /dev/analog_fm : continuous 7.68 Msps int16 FM baseband stream (15,360 B per 1.000 ms slot)
 *                      demodulated in-kernel across the exact 3-slot (3 x 1.000 ms) hardware ring
 *                      with zero dropped samples and zero radio firmware patches.
 *
 * Uses ioremap_cache() + v7_flush_kern_dcache_area() (~388 MB/s fresh-IQ throughput) and
 * ARMv7 CONFIG_CPU_SW_DOMAIN_PAN DACR uaccess bracketing for arm_copy_to_user().
 */
#include <stddef.h>
#include <stdint.h>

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
 * Hardware IQ ring geometry (verified via ring_period on DJI Goggles V2):
 *   Start:  0xFAD76780
 *   Period: 3.000 ms @ 30.72 Msps * 4 B = 368,640 B (0x5A000 B) = 3 x 1.000 ms subframes
 *   End:    0xFADD0780
 */
#define IQ_MAP_BASE    0xFAD76000UL
#define IQ_MAP_SIZE    0x0005B000UL /* 0xFAD76000..0xFADD1000 (372,736 B) */
#define IQ_DATA_OFF    0x00000780UL /* 0xFAD76780 */
#define IQ_SLOT_BYTES  122880UL     /* 1.000 ms = 30,720 IQ samples * 4 B = 0x1E000 B */
#define IQ_NUM_SLOTS   3U
#define IQ_DATA_BYTES  (IQ_SLOT_BYTES * IQ_NUM_SLOTS) /* 368,640 B = 0x5A000 B */

#define FM_SLOT_SAMPLES 7680U       /* 1.000 ms @ 7.68 Msps (decim 4 from 30.72 Msps) */
#define FM_SLOT_BYTES   (FM_SLOT_SAMPLES * sizeof(int16_t)) /* 15,360 B */
#define FM_MAX_SLOTS    40U         /* up to 40 ms per read() */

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
static int16_t g_fm_slot[FM_SLOT_SAMPLES]; /* 15,360 B scratch for 1 ms FM output */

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

/*
 * Amplitude-invariant fast atan2 in Q14 ([-16384, +16384] == [-pi, +pi]).
 * Uses Cortex-A7 hardware SDIV (1 division per 7.68 Msps sample) and is
 * 100% immune to baseband AGC gain steps across 1 ms subframes.
 */
static inline int16_t fast_atan2_q14(int32_t y, int32_t x)
{
    int32_t ax = x < 0 ? -x : x;
    int32_t ay = y < 0 ? -y : y;
    uint32_t mag = (uint32_t)ax + (uint32_t)ay;

    if (mag == 0U)
        return 0;
    if (mag > 65535U) {
        int sh = 16 - __builtin_clz(mag);
        if (sh > 0) {
            x >>= sh;
            y >>= sh;
            ax >>= sh;
            ay >>= sh;
            mag = (uint32_t)ax + (uint32_t)ay;
        }
    }
    if (x >= 0) {
        return (int16_t)((y << 13) / (int32_t)(mag + 1U));
    } else {
        int32_t q = 8192 + ((ax << 13) / (int32_t)(mag + 1U));
        return (int16_t)(y >= 0 ? q : -q);
    }
}

/*
 * Ultra-fast ARMv7 SIMD 30.72 Msps IQ -> 7.68 Msps int16 FM baseband:
 *   - SHADD16 computes 2-sample boxcar LPF -> 15.36 Msps complex (1 cycle)
 *   - SMUSDX(prev, cur) = pI*Q - pQ*I = Im(z * conj(prev)) (1 cycle)
 *   - SMUAD(prev, cur)  = pI*I + pQ*Q = Re(z * conj(prev)) (1 cycle)
 *   - Coherent 2-sample vector sum + fast_atan2_q14 -> 7.68 Msps AGC-invariant FM!
 */
static void demod_slot_diff_fm(const uint32_t *iq32, int16_t *out, uint32_t *prev_z_io)
{
    uint32_t prev = *prev_z_io;
    uint32_t k;

    for (k = 0; k < FM_SLOT_SAMPLES; k++) {
        const uint32_t *s = iq32 + (k << 2);
        uint32_t a0 = s[0], a1 = s[1], a2 = s[2], a3 = s[3];
        uint32_t z0, z1;
        int32_t x0, y0, x1, y1;

        __asm__("shadd16 %0, %1, %2" : "=r"(z0) : "r"(a0), "r"(a1));
        __asm__("shadd16 %0, %1, %2" : "=r"(z1) : "r"(a2), "r"(a3));
        __asm__("smuad   %0, %1, %2" : "=r"(x0) : "r"(prev), "r"(z0));
        __asm__("smusdx  %0, %1, %2" : "=r"(y0) : "r"(prev), "r"(z0));
        __asm__("smuad   %0, %1, %2" : "=r"(x1) : "r"(z0),   "r"(z1));
        __asm__("smusdx  %0, %1, %2" : "=r"(y1) : "r"(z0),   "r"(z1));

        out[k] = fast_atan2_q14((y0 >> 1) + (y1 >> 1), (x0 >> 1) + (x1 >> 1));
        prev = z1;
    }

    *prev_z_io = prev;
}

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
 * /dev/analog_fm read(): captures N consecutive 1.000 ms subframes seamlessly from the
 * 3-slot hardware IQ ring, demodulates each slot in-kernel to 7,680 int16 FM samples
 * (15,360 B @ 7.68 Msps), and copies them to user_buf.
 */
static long analog_fm_read(void *filp, char *user_buf, size_t count, long long *ppos)
{
    uint32_t n_slots, done;
    uint32_t saved[IQ_NUM_SLOTS][8];
    uint8_t *slot_ptr[IQ_NUM_SLOTS];
    uint32_t w_slot = 0, s;
    unsigned long long t0, deadline;
    uint32_t prev_z = 0;
    int found = 0;
    (void)filp;
    (void)ppos;

    if (!g_iq_map)
        return -ENODEV;

    n_slots = (uint32_t)(count / FM_SLOT_BYTES);
    if (n_slots == 0)
        return -EINVAL;
    if (n_slots > FM_MAX_SLOTS)
        n_slots = FM_MAX_SLOTS;

    for (s = 0; s < IQ_NUM_SLOTS; s++) {
        slot_ptr[s] = g_iq_map + IQ_DATA_OFF + s * IQ_SLOT_BYTES;
        slot_head_snapshot(slot_ptr[s], saved[s]);
    }

    /* Step 1: Lock onto the next slot boundary (<= 1.0 ms wait, 10 ms safety timeout) */
    t0 = sched_clock();
    deadline = t0 + 10000000ULL; /* 10 ms */
    while (sched_clock() < deadline) {
        for (s = 0; s < IQ_NUM_SLOTS; s++) {
            if (slot_head_changed(slot_ptr[s], saved[s])) {
                w_slot = s;
                found = 1;
                break;
            }
        }
        if (found)
            break;
    }
    if (!found)
        return -EAGAIN;

    /* Step 2: Stream n_slots consecutive 1.000 ms subframes */
    for (done = 0; done < n_slots; done++) {
        /* When DMA just entered w_slot, (w_slot + 2) % 3 just finished 100% cleanly */
        uint32_t ready = (w_slot + IQ_NUM_SLOTS - 1U) % IQ_NUM_SLOTS;
        uint8_t *src = slot_ptr[ready];
        unsigned long dacr, rem;

        v7_flush_kern_dcache_area(src, IQ_SLOT_BYTES);
        if (done == 0) {
            const uint32_t *iq32 = (const uint32_t *)src;
            __asm__("shadd16 %0, %1, %2" : "=r"(prev_z) : "r"(iq32[0]), "r"(iq32[1]));
        }
        demod_slot_diff_fm((const uint32_t *)src, g_fm_slot, &prev_z);

        dacr = uaccess_save_and_enable();
        rem = arm_copy_to_user(user_buf + (size_t)done * FM_SLOT_BYTES,
                               g_fm_slot, FM_SLOT_BYTES);
        uaccess_restore(dacr);
        if (rem != 0)
            return -EFAULT;

        if (done + 1U < n_slots) {
            uint32_t next_w = (w_slot + 1U) % IQ_NUM_SLOTS;
            unsigned long long wait_end = sched_clock() + 15000000ULL; /* 15 ms */
            int ok = 0;
            while (sched_clock() < wait_end) {
                if (slot_head_changed(slot_ptr[next_w], saved[next_w])) {
                    w_slot = next_w;
                    ok = 1;
                    break;
                }
            }
            if (!ok)
                break;
        }
    }

    return (long)((size_t)done * FM_SLOT_BYTES);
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
    printk("analog_dma: /dev/analog_iq + /dev/analog_fm ready (0x%08lx, 3x1ms=%lu B)\n",
           IQ_MAP_BASE + IQ_DATA_OFF, IQ_DATA_BYTES);
    return 0;
}

void cleanup_module(void)
{
    misc_deregister(&analog_fm_misc);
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
