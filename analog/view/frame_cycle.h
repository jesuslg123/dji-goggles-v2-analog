/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ANALOG_FRAME_CYCLE_H
#define ANALOG_FRAME_CYCLE_H
#include <pthread.h>
#include <stdint.h>

#define CYCLE_BUFFERS 3

typedef struct {
    const void *frame;
    const void *display;
    int plane;
    uint32_t session;
    uint64_t start;
} cycle_slot_t;

typedef struct {
    uint32_t returned, busy, pending;
    uint64_t total_ns, max_ns;
} cycle_stats_t;

typedef struct {
    pthread_mutex_t lock;
    cycle_slot_t slot[CYCLE_BUFFERS];
    cycle_stats_t stats;
    uint32_t session;
} frame_cycle_t;

/* A release may arrive after Back. Never clear ownership on re-entry. */
static inline void cycle_begin(frame_cycle_t *c)
{
    pthread_mutex_lock(&c->lock);
    c->session++;
    c->stats = (cycle_stats_t){.pending = c->stats.pending};
    pthread_mutex_unlock(&c->lock);
}

static inline cycle_stats_t cycle_stats(frame_cycle_t *c)
{
    pthread_mutex_lock(&c->lock);
    cycle_stats_t s = c->stats;
    pthread_mutex_unlock(&c->lock);
    return s;
}

/* Exactly one presenter. Callbacks can only free slots during the copy. */
static inline int cycle_choose(frame_cycle_t *c, int front)
{
    int next = -1;
    pthread_mutex_lock(&c->lock);
    for (int k = 1; k <= CYCLE_BUFFERS; k++) {
        int i = (front + k) % CYCLE_BUFFERS;
        if (!c->slot[i].frame) {
            next = i;
            break;
        }
    }
    if (next < 0)
        c->stats.busy++;
    pthread_mutex_unlock(&c->lock);
    return next;
}

/* Publish before calling HAL. The callback may run inside push_frame. */
static inline void cycle_submit(frame_cycle_t *c, int i, const void *frame,
                                const void *display, int plane, uint64_t now)
{
    pthread_mutex_lock(&c->lock);
    c->slot[i] = (cycle_slot_t){frame, display, plane, c->session, now};
    c->stats.pending++;
    pthread_mutex_unlock(&c->lock);
}

/* Never dereference a HAL return value. Match all three identities. */
static inline void cycle_finish(frame_cycle_t *c, const void *frame, const void *display,
                                int plane, uint64_t now, int failed)
{
    pthread_mutex_lock(&c->lock);
    for (int i = 0; i < CYCLE_BUFFERS; i++) {
        cycle_slot_t *s = &c->slot[i];
        if (!s->frame || s->frame != frame || s->display != display || s->plane != plane)
            continue;
        s->frame = NULL;
        c->stats.pending--;
        if (!failed && s->session == c->session) {
            uint64_t elapsed = now >= s->start ? now - s->start : 0;
            c->stats.returned++;
            c->stats.total_ns += elapsed;
            if (elapsed > c->stats.max_ns)
                c->stats.max_ns = elapsed;
        }
        break;
    }
    pthread_mutex_unlock(&c->lock);
}
#endif
