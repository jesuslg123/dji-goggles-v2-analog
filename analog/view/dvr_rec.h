/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * dvr_rec.h: writes compressed H.264 pictures to an MP4 file.
 *
 * rec_picture() only copies into memory and never waits, so a slow card cannot hold up the picture. A thread
 * writes. The file is in pieces of one key picture each (about 1 s) that are complete by themselves: after a
 * power cut all but the last pieces play. A card too slow for the stream loses pictures up to the next key one.
 *
 * An unfinished piece at the end can stop DJI's Playback for good. So an empty ANLG0001.rec lies beside the file while
 * it is written; where one is left, rec_mend_all() cuts the unfinished end off.
 */
#ifndef DVR_REC_H
#define DVR_REC_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define REC_HZ 90000u           /* of the times */
#define REC_BYTES (4u << 20)    /* pictures waiting: 8 s at 4 Mbit/s */
#define REC_PICS 1024u
#define REC_PIECE 256u          /* pictures in a piece, at most */
#define REC_SPARE_MB 50u        /* left free on the card */

typedef enum { REC_OK, REC_NO_CARD, REC_FULL, REC_ERROR } rec_state_t;

typedef struct {
    uint32_t at, len, time; /* at: in buf */
    int key;
} rec_pic_t;

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    pthread_t thread;
    uint8_t *buf;
    rec_pic_t pic[REC_PICS];
    uint32_t in, out;            /* pictures put in, and written. Only ever go up */
    uint32_t head;               /* where the next picture goes in buf */
    int need_key, stop;
    volatile rec_state_t state;
    volatile uint32_t lost;      /* pictures without room */
    int fd, w, h;
    uint8_t sps[64], pps[64];
    uint32_t nsps, npps;
    uint32_t piece, first, end;  /* first: time of the first picture. end: of the last one written */
    char path[256];
} rec_t;

/* ---- Boxes ---- */

typedef struct { uint8_t b[REC_PIECE * 12 + 1024]; uint32_t n; } box_t;

static void box_8(box_t *o, uint32_t v) { o->b[o->n++] = (uint8_t)v; }
static void box_16(box_t *o, uint32_t v) { box_8(o, v >> 8); box_8(o, v); }
static void box_32(box_t *o, uint32_t v) { box_16(o, v >> 16); box_16(o, v); }
static void box_0(box_t *o, uint32_t words) { while (words--) box_32(o, 0); }
static void box_put(box_t *o, const void *p, uint32_t n) { memcpy(o->b + o->n, p, n); o->n += n; }
static void box_set(box_t *o, uint32_t at, uint32_t v)
{
    uint32_t n = o->n;
    o->n = at;
    box_32(o, v);
    o->n = n;
}
static uint32_t box_open(box_t *o, const char *name)
{
    uint32_t at = o->n;
    box_32(o, 0);
    box_put(o, name, 4);
    return at;
}
static void box_close(box_t *o, uint32_t at) { box_set(o, at, o->n - at); }
static void box_matrix(box_t *o)
{
    box_32(o, 0x10000); box_0(o, 3); box_32(o, 0x10000); box_0(o, 3); box_32(o, 0x40000000);
}

/* The first box of our files. */
static const uint8_t rec_ftyp[32] = {0, 0, 0, 32, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 2, 0,
                                     'i', 's', 'o', 'm', 'i', 's', 'o', '5', 'a', 'v', 'c', '1', 'm', 'p', '4', '1'};

static void rec_header(const rec_t *r, box_t *o)
{
    uint32_t moov, trak, mdia, minf, stbl, a, b, c;

    o->n = 0;
    box_put(o, rec_ftyp, sizeof(rec_ftyp));
    moov = box_open(o, "moov");
    a = box_open(o, "mvhd"); box_0(o, 3); box_32(o, REC_HZ); box_0(o, 1); box_32(o, 0x10000); box_32(o, 0x01000000);
    box_0(o, 2); box_matrix(o); box_0(o, 6); box_32(o, 2); box_close(o, a);
    trak = box_open(o, "trak");
    a = box_open(o, "tkhd"); box_32(o, 3); box_0(o, 2); box_32(o, 1); box_0(o, 6); box_matrix(o);
    box_32(o, (uint32_t)(r->h * 4 / 3) << 16); box_32(o, (uint32_t)r->h << 16); box_close(o, a); /* analog video is 4:3 */
    mdia = box_open(o, "mdia");
    a = box_open(o, "mdhd"); box_0(o, 3); box_32(o, REC_HZ); box_0(o, 1); box_32(o, 0x55c40000); box_close(o, a);
    a = box_open(o, "hdlr"); box_0(o, 2); box_put(o, "vide", 4); box_0(o, 3); box_put(o, "Video", 6); box_close(o, a);
    minf = box_open(o, "minf");
    a = box_open(o, "vmhd"); box_32(o, 1); box_0(o, 2); box_close(o, a);
    a = box_open(o, "dinf"); b = box_open(o, "dref"); box_0(o, 1); box_32(o, 1);
    c = box_open(o, "url "); box_32(o, 1); box_close(o, c); box_close(o, b); box_close(o, a);
    stbl = box_open(o, "stbl");
    a = box_open(o, "stsd"); box_0(o, 1); box_32(o, 1);
    b = box_open(o, "avc1"); box_0(o, 1); box_32(o, 1); box_0(o, 4); box_16(o, (uint32_t)r->w); box_16(o, (uint32_t)r->h);
    box_32(o, 0x480000); box_32(o, 0x480000); box_0(o, 1); box_16(o, 1); box_0(o, 8); box_16(o, 24); box_16(o, 0xffff);
    c = box_open(o, "avcC"); box_8(o, 1); box_put(o, r->sps + 1, 3); box_8(o, 0xff); box_8(o, 0xe1);
    box_16(o, r->nsps); box_put(o, r->sps, r->nsps); box_8(o, 1); box_16(o, r->npps); box_put(o, r->pps, r->npps);
    if (r->sps[1] >= 100) { box_8(o, 0xfd); box_8(o, 0xf8); box_8(o, 0xf8); box_8(o, 0); } /* 4:2:0, 8 bits */
    box_close(o, c);
    c = box_open(o, "pasp"); box_32(o, (uint32_t)r->h * 4); box_32(o, (uint32_t)r->w * 3); box_close(o, c);
    box_close(o, b); box_close(o, a);
    a = box_open(o, "stts"); box_0(o, 2); box_close(o, a);
    a = box_open(o, "stsc"); box_0(o, 2); box_close(o, a);
    a = box_open(o, "stsz"); box_0(o, 3); box_close(o, a);
    a = box_open(o, "stco"); box_0(o, 2); box_close(o, a);
    box_close(o, stbl); box_close(o, minf); box_close(o, mdia); box_close(o, trak);
    a = box_open(o, "mvex"); b = box_open(o, "trex"); box_0(o, 1); box_32(o, 1); box_32(o, 1); box_0(o, 3);
    box_close(o, b); box_close(o, a);
    box_close(o, moov);
}

/* ---- The thread that writes ---- */

static int rec_write(int fd, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return errno == ENOSPC || errno == EFBIG ? REC_FULL : REC_ERROR;
        b += w;
        n -= (size_t)w;
    }
    return REC_OK;
}

static int rec_room(const char *path)
{
    struct statvfs v;
    return statvfs(path, &v) != 0 || (uint64_t)v.f_bavail * v.f_frsize > (uint64_t)REC_SPARE_MB << 20;
}

/* ---- Files that were not finished ---- */

/* The mark beside a file: its name with .rec */
static void rec_mark(const char *path, char *mark, size_t size)
{
    snprintf(mark, size, "%.*s.rec", (int)strlen(path) - 4, path);
}

static void rec_mark_set(const char *path)
{
    char s[256];
    int fd;
    rec_mark(path, s, sizeof(s));
    fd = open(s, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    fsync(fd);
    close(fd);
    *strrchr(s, '/') = 0;
    fd = open(s, O_RDONLY | O_CLOEXEC); /* the names are in the folder */
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
}

static void rec_mark_clear(const char *path)
{
    char s[256];
    rec_mark(path, s, sizeof(s));
    unlink(s);
}

/*
 * Cuts a file of ours after its last whole piece, and removes one without any. Returns the bytes cut off, or -1: it
 * could not, or the file is not as we write them, and then it is left alone.
 */
static long rec_mend(const char *path)
{
    uint8_t b[sizeof(rec_ftyp)];
    struct stat st;
    off_t at = 0, good = 0;
    long cut = -1;
    int fd = open(path, O_RDWR | O_CLOEXEC), box, e = 0;

    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    if (fstat(fd, &st) != 0)
        e = 1;
    for (box = 0; !e && st.st_size - at >= 8; box++) { /* ftyp, moov, then moof and mdat by turns */
        const char *want = box == 0 ? "ftyp" : box == 1 ? "moov" : box % 2 ? "mdat" : "moof";
        ssize_t n = pread(fd, b, box ? 8 : sizeof(b), at);
        uint32_t len = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
        static const uint8_t none[8];
        if (n < 8 || (box == 0 && memcmp(b, rec_ftyp, (size_t)n) != 0)) {
            e = 1;
        } else if (memcmp(b + 4, want, 4) != 0) {
            e = memcmp(b, none, 8) != 0; /* zeros: room that was never written */
            break;
        } else if (len < 8 || len > st.st_size - at) {
            break;
        } else {
            at += len;
            if (box > 1 && box % 2)
                good = at;
        }
    }
    if (!e && good == st.st_size && good)
        cut = 0;
    else if (!e && (good ? ftruncate(fd, good) == 0 && fsync(fd) == 0 : unlink(path) == 0))
        cut = (long)(st.st_size - good);
    close(fd);
    return cut;
}

/* All files in dir that have a mark. None may be open. Returns how many were looked at. */
static int rec_mend_all(const char *dir, void (*say)(const char *path, long cut))
{
    DIR *d = opendir(dir);
    struct dirent *f;
    char path[256];
    unsigned number;
    int n = 0, end;

    while (d && (f = readdir(d)) != NULL) {
        end = 0;
        if (strlen(f->d_name) != 12 || sscanf(f->d_name, "ANLG%4u.rec%n", &number, &end) != 1 || end != 12)
            continue;
        snprintf(path, sizeof(path), "%s/%.8s.mp4", dir, f->d_name);
        long cut = rec_mend(path);
        say(path, cut);
        if (cut >= 0)
            rec_mark_clear(path);
        n++;
    }
    if (d)
        closedir(d);
    return n;
}

/* n pictures from r->out on; end: when the last one ends. */
static int rec_piece(rec_t *r, box_t *o, uint32_t n, uint32_t end)
{
    const rec_pic_t *p0 = &r->pic[r->out % REC_PICS];
    uint32_t moof, traf, a, off, bytes = 0, i;
    int e;

    o->n = 0;
    moof = box_open(o, "moof");
    a = box_open(o, "mfhd"); box_0(o, 1); box_32(o, ++r->piece); box_close(o, a);
    traf = box_open(o, "traf");
    a = box_open(o, "tfhd"); box_32(o, 0x020000); box_32(o, 1); box_close(o, a);
    a = box_open(o, "tfdt"); box_0(o, 1); box_32(o, p0->time - r->first); box_close(o, a);
    a = box_open(o, "trun"); box_32(o, 0x000701); box_32(o, n); off = o->n; box_0(o, 1);
    for (i = 0; i < n; i++) {
        const rec_pic_t *p = &r->pic[(r->out + i) % REC_PICS];
        uint32_t next = i + 1 < n ? r->pic[(r->out + i + 1) % REC_PICS].time : end;
        box_32(o, next - p->time);
        box_32(o, p->len);
        box_32(o, p->key ? 0x02000000 : 0x01010000);
        bytes += p->len;
    }
    box_close(o, a); box_close(o, traf); box_close(o, moof);
    box_set(o, off, o->n + 8);
    box_32(o, bytes + 8);
    box_put(o, "mdat", 4);
    e = rec_write(r->fd, o->b, o->n);
    for (i = 0; i < n && !e; i++) {
        const rec_pic_t *p = &r->pic[(r->out + i) % REC_PICS];
        e = rec_write(r->fd, r->buf + p->at, p->len);
    }
    if (!e && fsync(r->fd) != 0)
        e = REC_ERROR;
    r->end = end;
    return e;
}

static void *rec_main(void *arg)
{
    rec_t *r = arg;
    box_t *o = malloc(sizeof(*o));
    int e = o ? REC_OK : REC_ERROR, first = 1;

    pthread_mutex_lock(&r->lock);
    while (!e) {
        uint32_t n = 0, have = r->in - r->out, end, last;
        while (n < have && n < REC_PIECE && (n == 0 || !r->pic[(r->out + n) % REC_PICS].key))
            n++;
        if (n == have && !r->stop) { /* the piece goes on, or nothing is there */
            pthread_cond_wait(&r->wake, &r->lock);
            continue;
        }
        if (n == 0)
            break;
        last = r->pic[(r->out + n - 1) % REC_PICS].time;
        end = n < have ? r->pic[(r->out + n) % REC_PICS].time : last + REC_HZ / (r->h == 576 ? 25 : 30);
        pthread_mutex_unlock(&r->lock);
        if (first) {
            r->first = r->pic[r->out % REC_PICS].time;
            rec_mark_set(r->path);
            rec_header(r, o);
            e = rec_write(r->fd, o->b, o->n);
            first = 0;
        }
        if (!e)
            e = rec_piece(r, o, n, end);
        if (!e && !rec_room(r->path))
            e = REC_FULL;
        pthread_mutex_lock(&r->lock);
        r->out += n;
    }
    r->state = (rec_state_t)e;
    pthread_mutex_unlock(&r->lock);
    free(o);
    return NULL;
}

/* ---- For the viewer ---- */

/* Is a card there? mount: where it goes. Without a card that is a plain folder of the disk above it. */
static inline int rec_card(const char *mount, const char *above)
{
    struct stat a, b;
    return stat(mount, &a) == 0 && stat(above, &b) == 0 && a.st_dev != b.st_dev;
}

/* The next part of the stream that starts with 0,0,1: returns its length and moves *p past it. */
static uint32_t rec_nal(const uint8_t **p, const uint8_t *end, const uint8_t **nal)
{
    const uint8_t *s = *p, *e;
    while (end - s >= 4 && !(s[0] == 0 && s[1] == 0 && s[2] == 1))
        s++;
    if (end - s < 4)
        return 0;
    s += 3;
    for (e = s; end - e >= 3 && !(e[0] == 0 && e[1] == 0 && e[2] <= 1); e++)
        ;
    if (end - e < 3)
        e = end;
    *p = e;
    while (e > s && e[-1] == 0) /* zeros after it are filling */
        e--;
    *nal = s;
    return (uint32_t)(e - s);
}

/* head: what the encoder gives before the first picture. dir must exist. */
static rec_state_t rec_start(rec_t *r, const char *dir, const uint8_t *head, uint32_t nhead, int w, int h)
{
    const uint8_t *p = head, *nal;
    uint32_t n;
    int i;

    memset(r, 0, sizeof(*r));
    r->w = w;
    r->h = h;
    r->need_key = 1;
    while ((n = rec_nal(&p, head + nhead, &nal)) != 0) {
        if ((nal[0] & 31) == 7 && n <= sizeof(r->sps))
            memcpy(r->sps, nal, r->nsps = n);
        else if ((nal[0] & 31) == 8 && n <= sizeof(r->pps))
            memcpy(r->pps, nal, r->npps = n);
    }
    if (r->nsps < 4 || r->npps == 0 || !(r->buf = malloc(REC_BYTES)))
        return r->state = REC_ERROR;
    for (i = 1, r->fd = -1; r->fd < 0 && i < 10000; i++) {
        snprintf(r->path, sizeof(r->path), "%s/ANLG%04d.mp4", dir, i);
        r->fd = open(r->path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (r->fd < 0 && errno != EEXIST)
            break;
    }
    if (r->fd >= 0 && !rec_room(r->path)) {
        close(r->fd);
        unlink(r->path);
        free(r->buf);
        return r->state = REC_FULL;
    }
    pthread_mutex_init(&r->lock, NULL);
    pthread_cond_init(&r->wake, NULL);
    if (r->fd < 0 || pthread_create(&r->thread, NULL, rec_main, r) != 0) {
        if (r->fd >= 0) {
            close(r->fd);
            unlink(r->path);
        }
        free(r->buf);
        return r->state = REC_ERROR;
    }
    return REC_OK;
}

/* time: REC_HZ per second. Returns 0 if there was no room, or a key picture is missing. */
static int rec_picture(rec_t *r, const uint8_t *data, uint32_t len, int key, uint32_t time)
{
    const uint8_t *p = data, *nal;
    uint32_t n, at, used, have, room = len + len / 3 + 64; /* a start code of 3 bytes becomes a length of 4 */
    int ok = 0;

    pthread_mutex_lock(&r->lock);
    have = r->in - r->out;
    if (have == 0)
        r->head = 0;
    at = r->head;
    if (have) { /* the oldest one waiting limits the room, before the end of buf or after going round */
        uint32_t tail = r->pic[r->out % REC_PICS].at;
        if (at > tail && at + room > REC_BYTES)
            at = 0;
        ok = at > tail || (at < tail && at + room < tail);
        if (at == 0 && tail == 0)
            ok = 0;
    } else {
        ok = room <= REC_BYTES;
    }
    ok = ok && have < REC_PICS && r->state == REC_OK && (key || !r->need_key);
    if (!ok) {
        r->need_key = 1;
        r->lost++;
    }
    pthread_mutex_unlock(&r->lock);
    if (!ok)
        return 0;

    for (used = 0; (n = rec_nal(&p, data + len, &nal)) != 0;) {
        uint8_t *b = r->buf + at + used;
        if ((nal[0] & 31) == 7 || (nal[0] & 31) == 8)
            continue; /* in the header already */
        b[0] = (uint8_t)(n >> 24); b[1] = (uint8_t)(n >> 16); b[2] = (uint8_t)(n >> 8); b[3] = (uint8_t)n;
        memcpy(b + 4, nal, n);
        used += n + 4;
    }
    pthread_mutex_lock(&r->lock);
    if (used) {
        rec_pic_t *q = &r->pic[r->in % REC_PICS];
        q->at = at;
        q->len = used;
        q->time = time;
        q->key = key;
        r->head = at + used;
        r->need_key = 0;
        r->in++;
        pthread_cond_signal(&r->wake);
    }
    pthread_mutex_unlock(&r->lock);
    return used != 0;
}

/* Writes what waits and closes the file: up to some seconds on a slow card. Not for the thread that shows the picture. */
static rec_state_t rec_stop(rec_t *r)
{
    pthread_mutex_lock(&r->lock);
    r->stop = 1;
    pthread_cond_signal(&r->wake);
    pthread_mutex_unlock(&r->lock);
    pthread_join(r->thread, NULL);
    if (close(r->fd) != 0 && r->state == REC_OK)
        r->state = REC_ERROR;
    if (r->piece == 0)
        unlink(r->path); /* no picture ever came */
    if (r->state == REC_OK || r->piece == 0 || rec_mend(r->path) >= 0)
        rec_mark_clear(r->path);
    free(r->buf);
    pthread_cond_destroy(&r->wake);
    pthread_mutex_destroy(&r->lock);
    return r->state;
}

#endif /* DVR_REC_H */
