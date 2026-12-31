/* SPDX-License-Identifier: GPL-2.0-only */
/* List the messages that the stock worker task of XC4500 #0 handles, and how long
 * each one keeps the core.
 *
 * In V01.07 (cp_X450a.bin) the task's control block is at 0x33C in data memory. The
 * receive routine leaves the message there, at +0x38. The message holds its id at
 * +0x1C and its content from +0x20. The state of the sync search is the upper half of
 * the word at 0x142A0. Read-only, from Linux.
 *
 * Output: one line per message with time and length in ns, a flag when Linux was away,
 * id, address, search state before and after, content. */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define DTCM 0xF8800000u
#define DTCM_BYTES 0x80000u
#define TASK (0x12AB0u / 4)     /* control block of the running task */
#define WORKER 0x33Cu
#define MESSAGE ((WORKER + 0x38u) / 4)
#define STATE (0x142A0u / 4)
#define ID 7u                   /* word of the message */
#define CONTENT 8u
#define WORDS 16u
#define MAX 8192u
#define GAP_NS 20000u           /* longer: Linux was preempted */

struct entry { uint64_t start, end; uint32_t at, id, before, after, word[WORDS]; int hole; };
struct list { struct entry e[MAX]; uint32_t n; int open; uint64_t last; };

static void look(struct list *l, const volatile uint32_t *mem, uint64_t ns)
{
    int hole = l->last && ns - l->last > GAP_NS;
    struct entry *e = l->n ? &l->e[l->n - 1] : NULL;
    uint32_t at, id;
    l->last = ns;
    if (l->open && hole)
        e->hole = 1;
    if (mem[TASK] != WORKER) {
        if (l->open) {
            e->end = ns;
            e->after = mem[STATE];
        }
        l->open = 0;
        return;
    }
    at = mem[MESSAGE];
    if (at % 4 || at < 0x1000 || at > DTCM_BYTES - 4 * (CONTENT + WORDS))
        return;                 /* no message yet */
    id = mem[at / 4 + ID];
    if (l->open && e->at == at && e->id == id)
        return;
    if (l->open) {
        e->end = ns;
        e->after = mem[STATE];
    }
    l->open = l->n < MAX;
    if (!l->open)
        return;
    e = &l->e[l->n++];
    memset(e, 0, sizeof *e);
    e->start = ns;
    e->at = at;
    e->id = id;
    e->hole = hole;
    e->before = mem[STATE];
    for (uint32_t k = 0; k < WORDS; k++)
        e->word[k] = mem[at / 4 + CONTENT + k];
}

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static int selftest(void)
{
    static uint32_t mem[DTCM_BYTES / 4];
    static struct list l;
    int ok = 1;
    mem[TASK] = 0x2F0;
    look(&l, mem, 1000);
    mem[TASK] = WORKER;
    look(&l, mem, 2000);        /* no message yet */
    mem[MESSAGE] = 0x3EC40;
    mem[0x3EC40 / 4 + ID] = 0xC469;
    mem[0x3EC40 / 4 + CONTENT] = 5;
    look(&l, mem, 3000);
    look(&l, mem, 4000);
    mem[MESSAGE] = 0x3ED00;     /* the next one, without leaving the task */
    mem[0x3ED00 / 4 + ID] = 0xC403;
    look(&l, mem, 5000);
    look(&l, mem, 90000);       /* Linux was away */
    mem[STATE] = 0xC0000;
    mem[TASK] = 0x2F0;
    look(&l, mem, 91000);
    ok &= l.n == 2 && !l.open;
    ok &= l.e[0].id == 0xC469 && l.e[0].start == 3000 && l.e[0].end == 5000
          && l.e[0].word[0] == 5 && !l.e[0].hole;
    ok &= l.e[1].id == 0xC403 && l.e[1].end == 91000 && l.e[1].hole
          && !l.e[1].before && l.e[1].after == 0xC0000;
    printf("xc_msgs selftest: %s\n", ok ? "passed" : "FAILED");
    return !ok;
}

int main(int argc, char **argv)
{
    static struct list l;
    unsigned long ms = argc == 2 ? strtoul(argv[1], NULL, 10) : 0;
    if (argc == 2 && !strcmp(argv[1], "--selftest"))
        return selftest();
    if (!ms || ms > 5000) {
        fprintf(stderr, "usage: %s MILLISECONDS (up to 5000) | --selftest\n", argv[0]);
        return 2;
    }
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);   /* never /dev/fmem here */
    const volatile uint32_t *mem = fd < 0 ? MAP_FAILED :
        mmap(NULL, DTCM_BYTES, PROT_READ, MAP_SHARED, fd, (off_t)DTCM);
    if (mem == MAP_FAILED) {
        perror("/dev/mem");
        return 1;
    }
    uint64_t start = now_ns(), ns = start, looks = 0;
    for (; ns - start < ms * 1000000ull; looks++)
        look(&l, mem, ns = now_ns());
    printf("# %u messages, %llu looks\n", l.n, (unsigned long long)looks);
    for (uint32_t k = 0; k < l.n - (uint32_t)l.open; k++) {
        const struct entry *e = &l.e[k];
        printf("%llu %llu %d %X %X %08X %08X", (unsigned long long)(e->start - start),
               (unsigned long long)(e->end - e->start), e->hole, e->id, e->at,
               e->before, e->after);
        for (uint32_t w = 0; w < WORDS; w++)
            printf(" %08X", e->word[w]);
        putchar('\n');
    }
    return 0;
}
