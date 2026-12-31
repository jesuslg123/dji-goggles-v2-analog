/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ANALOG_ICC_WAIT_H
#define ANALOG_ICC_WAIT_H
#include <pthread.h>
#include <stdint.h>
#include <unistd.h>

/* Every request to the display processor is a message at some physical address. Its answer carries
 * the same address, and all threads of the process take answers from one queue. libduml_hal looks
 * only at the first answer. If it is not its own, it sleeps 1 ms and looks again, 11 times for a
 * push; then it frees the message and fails. The answer still comes, nobody takes it, and it hides
 * all the later ones.
 *
 * These wrap its send and peek. While `active`, a peek waits longer for the caller's own answer, so
 * a push does not give up early, and removes a first answer that no thread waits for. */
#define ICC_MESSAGE_BYTES 0x7B0u /* only the display messages */
#define ICC_THREADS 32
#define ICC_PEEKS 11             /* a request that peeks more often than this waits by itself */
#ifndef ICC_WAIT_STEPS
#define ICC_WAIT_STEPS 20        /* 1 ms each, per peek: 220 ms in all before a push gives up */
#endif
#define ICC_ORPHAN_SEEN 5        /* looks in a row before an answer counts as abandoned */
_Static_assert(ICC_WAIT_STEPS > ICC_ORPHAN_SEEN, "an abandoned answer would never be removed");

typedef int32_t (*icc_send_fn)(void *h, uint32_t core, uint32_t phys, uint32_t bytes, uint32_t timeout);
typedef int32_t (*icc_peek_fn)(void *h, uint32_t *phys, uint32_t *bytes, uint16_t *flags, uint32_t timeout);
/* `answer` gets two words, address and size; `room` is 8 on entry. */
typedef int32_t (*icc_receive_fn)(void *h, uint32_t *answer, uint32_t *room, uint16_t *flags, uint32_t timeout);

typedef struct {
    int thread;     /* 0: free */
    uint32_t phys;  /* its latest request */
    int peeks;      /* left to lengthen; 0 once answered */
} icc_request_t;

typedef struct {
    pthread_mutex_t lock;
    icc_request_t request[ICC_THREADS];
    int full;       /* a thread did not fit: an unknown answer may have an owner */
    uint32_t longer, longest, removed, gave_up_empty, gave_up_other;
} icc_wait_t;

static inline icc_request_t *icc_find(icc_wait_t *w, int thread)
{
    for (int i = 0; i < ICC_THREADS; i++)
        if (w->request[i].thread == thread)
            return &w->request[i];
    return NULL;
}

static inline int32_t icc_send(icc_wait_t *w, icc_send_fn real, int thread, void *h, uint32_t core,
                               uint32_t phys, uint32_t bytes, uint32_t timeout)
{
    if (bytes == ICC_MESSAGE_BYTES) {
        /* Before sending: the answer must never be seen without its owner. */
        pthread_mutex_lock(&w->lock);
        icc_request_t *r = icc_find(w, thread);
        if (!r)
            r = icc_find(w, 0);
        if (r)
            *r = (icc_request_t){thread, phys, ICC_PEEKS};
        else
            w->full = 1;
        pthread_mutex_unlock(&w->lock);
    }
    return real(h, core, phys, bytes, timeout);
}

static inline int icc_owned(icc_wait_t *w, uint32_t phys)
{
    for (int i = 0; i < ICC_THREADS; i++)
        if (w->request[i].thread && w->request[i].phys == phys)
            return 1;
    return w->full;
}

/* Take the first answer out if it is still `phys` and nobody waits for it. With the lock held no
 * thread can start a request, and a thread that is taking its own answer has that one first. */
static inline int icc_remove(icc_wait_t *w, icc_peek_fn peek, icc_receive_fn receive, void *h,
                             uint32_t phys, uint32_t timeout)
{
    uint32_t first, bytes, answer[2], room = sizeof(answer);
    uint16_t flags;
    int done = 0;
    pthread_mutex_lock(&w->lock);
    if (!icc_owned(w, phys) && peek(h, &first, &bytes, &flags, timeout) == 0 && first == phys)
        done = receive(h, answer, &room, &flags, timeout) == 0;
    w->removed += (uint32_t)done;
    pthread_mutex_unlock(&w->lock);
    return done;
}

static inline int32_t icc_peek(icc_wait_t *w, icc_peek_fn peek, icc_receive_fn receive, int thread,
                               int active, void *h, uint32_t *phys, uint32_t *bytes, uint16_t *flags,
                               uint32_t timeout)
{
    int32_t rc = peek(h, phys, bytes, flags, timeout);
    uint32_t mine = 0, last = 0;
    int peeks = 0, seen = 0, steps = 0;

    pthread_mutex_lock(&w->lock);
    icc_request_t *r = icc_find(w, thread);
    if (r && r->peeks > 0) {
        mine = r->phys;
        peeks = r->peeks--;
        if (rc == 0 && *phys == mine)
            r->peeks = 0;
    }
    pthread_mutex_unlock(&w->lock);
    if (!active || !peeks || (rc == 0 && *phys == mine))
        return rc;

    for (; steps < ICC_WAIT_STEPS && !(rc == 0 && *phys == mine); steps++) {
        seen = rc == 0 && *phys == last ? seen + 1 : 0;
        last = rc == 0 ? *phys : 0;
        if (seen >= ICC_ORPHAN_SEEN && icc_remove(w, peek, receive, h, last, timeout))
            seen = 0;
        else
            usleep(1000);
        rc = peek(h, phys, bytes, flags, timeout);
    }

    pthread_mutex_lock(&w->lock);
    uint32_t waited = (uint32_t)((ICC_PEEKS - peeks) * ICC_WAIT_STEPS + steps);
    w->longer++;
    if (waited > w->longest)
        w->longest = waited;
    if (rc == 0 && *phys == mine)
        r->peeks = 0; /* only this thread changes its own entry */
    else if (peeks == 1 && rc != 0)
        w->gave_up_empty++;
    else if (peeks == 1)
        w->gave_up_other++;
    pthread_mutex_unlock(&w->lock);
    return rc;
}
#endif
