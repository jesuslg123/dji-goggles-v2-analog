/* SPDX-License-Identifier: GPL-2.0-only */
/* The answer queue of the display, with the request loop of libduml_hal in front of it: one thread
 * pushes, one waits without limit for returned frames. A late answer must jam the plain calls and
 * not the wrapped ones. */
#define ICC_WAIT_STEPS 8
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "icc_wait.h"

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
enum { ROOM = 1024 };
static struct { uint32_t phys; int64_t at; } queue[ROOM];
static int queued;
static uint32_t late_phys, late_ms;     /* the request answered late */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static icc_wait_t w;
static int wrapped, active;
static _Atomic int stop;
static uint32_t received[ROOM];
static int n_received, bad_call;

static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* A busy or virtual computer sleeps much longer than asked. The requests count sleeps of 1 ms, so all times here follow
 * what such a sleep really takes; 1.25 ms or less counts as usual. */
static double slow = 1;
static void measure_sleep(void)
{
    int64_t t = now_us();
    for (int i = 0; i < 40; i++)
        usleep(1000);
    slow = (double)(now_us() - t) / 40 / 1250;
    if (slow < 1)
        slow = 1;
}

static int32_t fake_send(void *h, uint32_t core, uint32_t phys, uint32_t bytes, uint32_t timeout)
{
    (void)h; (void)core; (void)bytes; (void)timeout;
    pthread_mutex_lock(&lock);
    if (queued == ROOM) {
        puts("FAIL: queue full");
        _Exit(1);
    }
    queue[queued].phys = phys;
    /* A frame comes back once per picture, 5 ms here; a push is answered at once. */
    queue[queued++].at = now_us() + (int64_t)(slow * (phys >> 28 == 2 ? 5000 : phys == late_phys ? late_ms * 1000 : 0));
    pthread_mutex_unlock(&lock);
    return 0;
}

static int first(void) /* the answers come in the order in which they are ready */
{
    int best = -1;
    for (int i = 0; i < queued; i++)
        if (queue[i].at <= now_us() && (best < 0 || queue[i].at < queue[best].at))
            best = i;
    return best;
}

static int32_t fake_peek(void *h, uint32_t *phys, uint32_t *bytes, uint16_t *flags, uint32_t timeout)
{
    (void)h; (void)timeout;
    pthread_mutex_lock(&lock);
    int i = first();
    if (i >= 0) {
        *phys = queue[i].phys;
        *bytes = ICC_MESSAGE_BYTES;
        *flags = 0;
    }
    pthread_mutex_unlock(&lock);
    return i < 0 ? -1001 : 0;
}

static int32_t fake_receive(void *h, uint32_t *answer, uint32_t *room, uint16_t *flags, uint32_t timeout)
{
    (void)h; (void)flags; (void)timeout;
    pthread_mutex_lock(&lock);
    int i = first();
    if (i < 0 || *room != 8)
        bad_call = 1;
    else {
        answer[0] = received[n_received++ % ROOM] = queue[i].phys;
        answer[1] = ICC_MESSAGE_BYTES;
        queue[i] = queue[--queued];
    }
    pthread_mutex_unlock(&lock);
    return i < 0 ? -1001 : 0;
}

/* The loop at 0x2D2BC of the library. */
static int request(int thread, uint32_t phys, int limit)
{
    uint32_t got, answer[2], bytes, room = 8;
    uint16_t flags;
    if (wrapped)
        icc_send(&w, fake_send, thread, NULL, 1, phys, ICC_MESSAGE_BYTES, 0);
    else
        fake_send(NULL, 1, phys, ICC_MESSAGE_BYTES, 0);
    for (int n = 0; (limit < 0 && !stop) || n <= limit; n++) {
        int32_t rc = wrapped ? icc_peek(&w, fake_peek, fake_receive, thread, active, NULL, &got, &bytes, &flags, 1000)
                             : fake_peek(NULL, &got, &bytes, &flags, 1000);
        if (rc == 0 && got == phys)
            return fake_receive(NULL, answer, &room, &flags, 1000) || answer[0] != phys ? -1 : 0;
        usleep(1000);
    }
    return -1001;
}

static _Atomic int returned;
static void *pop_thread(void *arg)
{
    (void)arg;
    for (uint32_t n = 0; !stop; n++)
        if (request(2, 0x20000000 + n * 0x1000, -1) == 0)
            returned++;
    return NULL;
}

/* 20 pushes, the fifth answered after `ms`. Returns how many were taken. */
static int run(int use, int on, uint32_t ms, int *after)
{
    pthread_t pop;
    int taken = 0;
    measure_sleep();
    wrapped = use; active = on; stop = queued = n_received = returned = bad_call = 0;
    late_phys = 0x10004000; late_ms = ms;
    w = (icc_wait_t){.lock = PTHREAD_MUTEX_INITIALIZER};
    pthread_create(&pop, NULL, pop_thread, NULL);
    for (uint32_t n = 0; n < 20; n++) {
        int before = returned;
        taken += request(1, 0x10000000 + n * 0x1000, 10) == 0;
        usleep((useconds_t)(8000 * slow)); /* pictures come at a steady pace, so the late answer arrives in between */
        if (n == 19) {
            usleep((useconds_t)(20000 * slow));
            *after = returned - before;
        }
    }
    stop = 1;
    pthread_join(pop, NULL);
    return taken;
}

static int one_thread(void)
{
    uint32_t phys, bytes;
    uint16_t flags;
    /* An answer with an owner stays, whoever looks. */
    w = (icc_wait_t){.lock = PTHREAD_MUTEX_INITIALIZER};
    queued = n_received = bad_call = 0;
    icc_send(&w, fake_send, 1, NULL, 1, 0x1000, ICC_MESSAGE_BYTES, 0);
    icc_send(&w, fake_send, 2, NULL, 1, 0x2000, ICC_MESSAGE_BYTES, 0);
    for (int i = 0; i < ICC_PEEKS; i++)
        CHECK(icc_peek(&w, fake_peek, fake_receive, 2, 1, NULL, &phys, &bytes, &flags, 0) == 0 && phys == 0x1000);
    CHECK(n_received == 0 && w.gave_up_other == 1 && w.gave_up_empty == 0);
    /* After its turns a request looks once, as without us: "wait for ever" can end when it wants. */
    int64_t t = now_us();
    icc_peek(&w, fake_peek, fake_receive, 2, 1, NULL, &phys, &bytes, &flags, 0);
    CHECK(now_us() - t < 1000 && w.gave_up_other == 1);
    /* Thread 1 asks again: its old answer has no owner now, and only that one goes. */
    icc_send(&w, fake_send, 1, NULL, 1, 0x3000, ICC_MESSAGE_BYTES, 0);
    icc_send(&w, fake_send, 2, NULL, 1, 0x2000, ICC_MESSAGE_BYTES, 0);
    for (int i = 0; i < 4; i++)
        icc_peek(&w, fake_peek, fake_receive, 2, 1, NULL, &phys, &bytes, &flags, 0);
    CHECK(phys == 0x2000 && w.removed == 1 && n_received == 1 && received[0] == 0x1000);
    /* Without room for a thread nothing is removed. */
    w = (icc_wait_t){.lock = PTHREAD_MUTEX_INITIALIZER};
    queued = n_received = 0;
    fake_send(NULL, 1, 0x9000, ICC_MESSAGE_BYTES, 0);
    for (int i = 1; i <= ICC_THREADS + 1; i++)
        icc_send(&w, fake_send, i, NULL, 1, 0x100000u + (uint32_t)i, ICC_MESSAGE_BYTES, 0);
    for (int i = 0; i < ICC_PEEKS; i++)
        icc_peek(&w, fake_peek, fake_receive, 1, 1, NULL, &phys, &bytes, &flags, 0);
    CHECK(w.full && n_received == 0);
    /* Other messages are not ours to follow. */
    w = (icc_wait_t){.lock = PTHREAD_MUTEX_INITIALIZER};
    icc_send(&w, fake_send, 7, NULL, 1, 0x5000, 64, 0);
    CHECK(!icc_find(&w, 7) && !bad_call);
    return 0;
}

int main(void)
{
    int after, taken;
    taken = run(0, 1, 40, &after);
    printf("plain: %d of 20 pushes, %d frames returned at the end\n", taken, after);
    CHECK(taken <= 8 && after == 0);     /* some pass before the late answer comes */
    taken = run(1, 0, 40, &after);
    CHECK(taken <= 8 && after == 0);    /* wrapped but not in analog mode: as before */
    taken = run(1, 1, 30, &after);
    printf("wrapped: %d of 20, longest %u steps\n", taken, w.longest);
    CHECK(taken == 20 && after > 0 && w.removed == 0 && w.gave_up_empty + w.gave_up_other == 0);
    taken = run(1, 1, 150, &after);     /* later than the longer wait: give up, then clean up */
    printf("wrapped, very late: %d of 20, removed %u\n", taken, w.removed);
    CHECK(taken >= 18 && taken < 20 && after > 0 && w.removed == 1 && !bad_call);
    CHECK(one_thread() == 0);
    puts("display answer queue passed");
    return 0;
}
