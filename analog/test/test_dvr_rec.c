/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_dvr_rec: the MP4 writer and the encoder's words.
 *   test_dvr_rec                    the checks; files go to build/dvr/
 *   test_dvr_rec IN.h264 W H DIR    an H.264 stream to an MP4, to open in a player
 */
#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

/* A card that is slow, or full. */
static volatile int g_slow_us;
static volatile long g_card = -1;
static ssize_t card_write(int fd, const void *p, size_t n)
{
    extern ssize_t write(int, const void *, size_t);
    if (g_slow_us)
        usleep((useconds_t)g_slow_us);
    if (g_card >= 0 && (long)n > g_card) {
        extern int card_errno(void);
        return card_errno();
    }
    if (g_card >= 0)
        g_card -= (long)n;
    return write(fd, p, n > 5000 ? 5000 : n); /* a card may take less than asked */
}
#define write card_write
#include "../view/dvr_rec.h"
#undef write
#include "j1_words.h"

int card_errno(void) { errno = ENOSPC; return -1; }

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)

static rec_t g_r;
static uint8_t g_file[24 << 20];
static uint32_t g_size;

static uint32_t be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* Picture k: its number, then bytes that depend on it, never 0, so that no start code is in it. */
static uint32_t make(uint8_t *b, uint32_t k, uint32_t len, int key)
{
    uint32_t i, n = 0;
    b[n++] = 0; b[n++] = 0; b[n++] = 0; b[n++] = 1;
    b[n++] = key ? 0x65 : 0x41;
    for (i = 0; i < 4; i++)
        b[n++] = (uint8_t)(1 + ((k >> (6 * i)) & 63));
    while (n < len + 4) {
        b[n] = (uint8_t)(1 + (k * 7 + n * 13) % 255);
        n++;
    }
    return n;
}

static void load(void)
{
    FILE *f = fopen(g_r.path, "rb");
    g_size = f ? (uint32_t)fread(g_file, 1, sizeof(g_file), f) : 0;
    if (f)
        fclose(f);
}

/* Goes through the pieces: how many pictures, and are they what was put in? size: how much of the file is there. */
static uint32_t pictures(uint32_t size, uint32_t *total, uint32_t *longest)
{
    static uint8_t want[200000];
    uint32_t at = 0, count = 0, piece = 0;
    *total = *longest = 0;
    while (at + 8 <= size && at + be(g_file + at) <= size) {
        const uint8_t *m = g_file + at, *run, *d;
        uint32_t n, i, len = be(m);
        if (memcmp(m + 4, "moof", 4) != 0) {
            at += len;
            continue;
        }
        if (at + len + 8 > size || at + len + be(m + len) > size)
            break; /* cut off */
        CHECK(be(m + 20) == ++piece, "piece %u has number %u", piece, be(m + 20));
        CHECK(!memcmp(m + 8 + 16 + 8 + 16 + 4, "tfdt", 4) && be(m + 8 + 16 + 8 + 16 + 12) == *total, "piece %u starts at %u, not %u",
              piece, be(m + 8 + 16 + 8 + 16 + 12), *total);
        run = m + 8 + 16 + 8 + 16 + 16;
        CHECK(!memcmp(run + 4, "trun", 4), "no trun");
        n = be(run + 12);
        CHECK(be(run + 16) == len + 8, "the pictures do not start where it says");
        d = m + len + 8;
        for (i = 0; i < n; i++) {
            const uint8_t *e = run + 20 + 12 * i;
            uint32_t k = 0, j, size_k = be(e + 4), w;
            int key = be(e + 8) == 0x02000000;
            for (j = 0; j < 4; j++)
                k |= (uint32_t)(d[5 + j] - 1) << (6 * j);
            if (size_k < 9 || size_k > sizeof(want)) {
                CHECK(0, "picture %u has %u bytes", k, size_k);
                return count;
            }
            w = make(want, k, size_k - 4, key);
            CHECK(be(d) == size_k - 4 && w == size_k && !memcmp(d + 4, want + 4, size_k - 4), "picture %u is not what was put in", k);
            CHECK(key || i > 0, "a piece without a key picture first");
            *total += be(e);
            *longest = be(e) > *longest ? be(e) : *longest;
            d += size_k;
            count++;
        }
        CHECK((uint32_t)(d - (m + len)) == be(m + len), "mdat has the wrong length");
        at += len + be(m + len);
    }
    return count;
}

static void put(uint32_t from, uint32_t to, uint32_t len, int pause_us)
{
    static uint8_t b[200000];
    uint32_t k;
    for (k = from; k < to; k++) {
        int key = k % 30 == 0;
        uint32_t n = make(b, k, key ? len * 4 : len + k % 97, key);
        rec_picture(&g_r, b, n, key, k * 3000u + 0xfffff000u); /* the time goes round */
        if (pause_us)
            usleep((useconds_t)pause_us);
    }
}

static void test_file(void)
{
    uint32_t total, longest, n, cut;

    CHECK(rec_start(&g_r, "build/dvr", j1_head, sizeof(j1_head), 720, 480) == REC_OK, "no start");
    CHECK(g_r.nsps == 27 && g_r.npps == 4, "header: %u and %u bytes", g_r.nsps, g_r.npps);
    put(5, 900, 3000, 0); /* the first 25 come before a key picture */
    CHECK(rec_stop(&g_r) == REC_OK, "error");
    CHECK(g_r.lost == 25, "%u lost, not 25", g_r.lost);
    load();
    CHECK(!memcmp(g_file + 4, "ftyp", 4) && !memcmp(g_file + be(g_file) + 4, "moov", 4), "no header");
    n = pictures(g_size, &total, &longest);
    CHECK(n == 870 && total == 870 * 3000, "%u pictures, %u long", n, total);
    printf("mp4: %u pictures, %.1f s, %u bytes\n", n, total / 90000.0, g_size);
    for (cut = g_size - 1; cut > g_size / 2; cut -= 99991) { /* the power goes */
        uint32_t k = pictures(cut, &total, &longest);
        CHECK(k % 30 == 0 && k + 60 + 30 >= (uint64_t)870 * cut / g_size, "cut at %u: only %u pictures", cut, k);
    }

    CHECK(rec_start(&g_r, "build/dvr", j1_head, sizeof(j1_head), 720, 480) == REC_OK, "no second start");
    CHECK(strstr(g_r.path, "ANLG0002.mp4") != NULL, "the second file is %s", g_r.path);
    rec_stop(&g_r);
    CHECK(access(g_r.path, F_OK) != 0, "an empty file stays");
    CHECK(rec_start(&g_r, "build/dvr/none", j1_head, sizeof(j1_head), 720, 480) == REC_ERROR, "starts without a folder");
    CHECK(rec_start(&g_r, "build/dvr", j1_head, 12, 720, 480) == REC_ERROR, "starts without a description");
    CHECK(!rec_card("build/dvr", "build"), "a plain folder taken for a card");
}

static void test_card(void)
{
    uint32_t total, longest, n;
    struct timespec a, b;

    /* So slow that memory runs out: pictures are lost, the caller does not wait, the rest is right. */
    CHECK(rec_start(&g_r, "build/dvr", j1_head, sizeof(j1_head), 720, 480) == REC_OK, "no start");
    g_slow_us = 2000;
    clock_gettime(CLOCK_MONOTONIC, &a);
    put(0, 1500, 20000, 100);
    clock_gettime(CLOCK_MONOTONIC, &b);
    g_slow_us = 0;
    CHECK(rec_stop(&g_r) == REC_OK, "error");
    load();
    n = pictures(g_size, &total, &longest);
    CHECK(g_r.lost > 0 && n + g_r.lost == 1500, "%u written, %u lost", n, g_r.lost);
    CHECK(b.tv_sec - a.tv_sec < 3, "the caller waited for the card");
    printf("slow card: %u written, %u lost, the longest gap %.1f s\n", n, g_r.lost, longest / 90000.0);

    CHECK(rec_start(&g_r, "build/dvr", j1_head, sizeof(j1_head), 720, 480) == REC_OK, "no start");
    g_card = 300000;
    put(0, 300, 3000, 200);
    usleep(50000);
    CHECK(g_r.state == REC_FULL, "a full card is not noticed: %d", g_r.state);
    CHECK(rec_stop(&g_r) == REC_FULL, "a full card is not reported");
    g_card = -1;
    load();
    n = pictures(g_size, &total, &longest);
    CHECK(n > 0 && n % 30 == 0, "full card: %u pictures", n);
    CHECK(rec_mend(g_r.path) == 0, "full card: the end is not whole");
    printf("full card: %u pictures stay\n", n);
}

static long g_cut;
static int g_said;
static void say(const char *path, long cut) { (void)path; g_cut = cut; g_said++; }

static void write_file(const char *path, const void *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(p, 1, n, f) == n, "cannot write %s", path);
    if (f)
        fclose(f);
}

static long size_of(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

/* The power goes at any byte: what stays is the longest part that ends with a whole piece. */
static void test_mend(void)
{
    static const char mp4[] = "build/dvr/mend/ANLG0001.mp4", mark[] = "build/dvr/mend/ANLG0001.rec";
    static uint8_t other[400];
    uint32_t ends[16], n = 0, at, size, cuts = 0, i;
    int zeros;

    CHECK(mkdir("build/dvr/mend", 0755) == 0, "no folder");
    CHECK(rec_start(&g_r, "build/dvr/mend", j1_head, sizeof(j1_head), 720, 480) == REC_OK, "no start");
    put(0, 65, 300, 0);
    usleep(100000);
    CHECK(access(mark, F_OK) == 0, "no mark while it records");
    CHECK(rec_stop(&g_r) == REC_OK && access(mark, F_OK) != 0, "the mark stays");
    load();
    for (at = 0; at < g_size; at += be(g_file + at))
        if (!memcmp(g_file + at + 4, "mdat", 4))
            ends[n++] = at + be(g_file + at);
    CHECK(n == 3 && ends[2] == g_size, "%u pieces", n);
    for (zeros = 0; zeros < 2; zeros++) /* the rest is missing, or was never written */
        for (size = 0; size <= g_size; size += size < 2000 || (size > ends[0] - 20 && size < ends[0] + 700) || size > g_size - 20 ? 1 : 61) {
            long want = 0, is;
            static uint8_t b[1 << 20];
            for (i = 0; i < n; i++)
                want = ends[i] <= size ? (long)ends[i] : want;
            memset(b, 0, sizeof(b));
            memcpy(b, g_file, size);
            if (zeros) { /* only where a box begins can that be seen */
                for (at = 0; at < size; at += be(g_file + at))
                    ;
                if (at != size || size == 0)
                    continue;
            }
            write_file(mp4, b, size + (zeros ? 500 : 0));
            write_file(mark, "", 0);
            CHECK(rec_mend_all("build/dvr/mend", say) == 1, "not found");
            is = size_of(mp4);
            CHECK(is == (want ? want : -1) && access(mark, F_OK) != 0 && g_cut == (long)size + (zeros ? 500 : 0) - want,
                  "cut at %u: %ld stay, not %ld", size, is, want);
            cuts++;
        }
    printf("mend: %u cuts\n", cuts);

    /* Left alone: no mark, and files that somebody else put there under that name. */
    g_said = 0;
    write_file(mp4, g_file, g_size - 3);
    CHECK(rec_mend_all("build/dvr/mend", say) == 0 && size_of(mp4) == (long)g_size - 3, "a file without a mark was changed");
    memset(other, 7, sizeof(other));
    write_file(mark, "", 0);
    write_file(mp4, other, sizeof(other));
    rec_mend_all("build/dvr/mend", say);
    CHECK(g_cut == -1 && size_of(mp4) == sizeof(other), "another file was changed");
    memcpy(other, rec_ftyp, 32);
    memcpy(other + 32, "\0\0\0\x20moov", 8);
    memcpy(other + 64, "\0\0\1\0mdat", 8);
    write_file(mp4, other, sizeof(other));
    rec_mend_all("build/dvr/mend", say);
    CHECK(g_cut == -1 && size_of(mp4) == sizeof(other), "an MP4 that is not in pieces was changed");
    unlink(mp4);
    CHECK(rec_mend_all("build/dvr/mend", say) == 1 && access(mark, F_OK) != 0, "a mark without a file stays");
}

/* Four pictures of the emulator for each size: only the words that change, and a sum over the others. */
static void test_words(void)
{
    static const struct { int h; uint32_t k; int qp; uint32_t v[11]; } want[] = {
        {480, 0, 0x2a, {0x012a0000, 0x00000201, 0x00000001, 0xc1000000, 0xc1080000, 0xd0000000, 0xd0056400, 0xd0002000, 0xd0058400, 0xd8000000, 0xd8000000}},
        {480, 1, 0x2a, {0x012a0001, 0x00010200, 0x00010001, 0xc1100000, 0xc1180000, 0xd0002000, 0xd0058400, 0xd0085400, 0xd00db800, 0xd8100000, 0xd8100000}},
        {480, 30, 0x26, {0x01260000, 0x00000201, 0x000e0001, 0xc2e00000, 0xc2e80000, 0xd0085400, 0xd00db800, 0xd0002000, 0xd0058400, 0xd9e00000, 0xd9e00000}},
        {480, 32, 0x26, {0x01260001, 0x00020200, 0x00000001, 0xc3000000, 0xc3080000, 0xd0085400, 0xd00db800, 0xd0002000, 0xd0058400, 0xda000000, 0xda000000}},
        {576, 0, 0x2a, {0x012a0000, 0x00000201, 0x00000001, 0xc1000000, 0xc1080000, 0xd0000000, 0xd0067800, 0xd0002000, 0xd0069800, 0xd8000000, 0xd8000000}},
        {576, 1, 0x2a, {0x012a0001, 0x00010200, 0x00010001, 0xc1100000, 0xc1180000, 0xd0002000, 0xd0069800, 0xd009f800, 0xd0107000, 0xd8100000, 0xd8100000}},
        {576, 25, 0x1c, {0x011c0000, 0x00000201, 0x00090001, 0xc2900000, 0xc2980000, 0xd0002000, 0xd0069800, 0xd009f800, 0xd0107000, 0xd9900000, 0xd9900000}},
        {576, 32, 0x26, {0x01260001, 0x00070200, 0x00000001, 0xc3000000, 0xc3080000, 0xd009f800, 0xd0107000, 0xd0002000, 0xd0069800, 0xda000000, 0xda000000}},
    };
    static const uint8_t at[11] = {1, 6, 7, 94, 96, 98, 100, 106, 108, 114, 116};
    uint32_t w[J1_WORDS], i, j, sum;
    int qp = 26;
    int32_t beyond = 0;

    for (i = 0; i < 8; i++) {
        uint32_t k = want[i].k;
        j1_words_for(want[i].h, w, k, want[i].qp, 0xc1000000u + (k << 20), 0xc1080000u + (k << 20), 0xd0000000u, 0xd8000000u + (k << 20),
                 720 * 480);
        for (j = 0; j < 11; j++) {
            CHECK(w[at[j]] == want[i].v[j], "picture %u, word %u: %08x, not %08x", k, at[j], w[at[j]], want[i].v[j]);
            w[at[j]] = 0;
        }
        for (j = sum = 0; j < J1_WORDS; j++)
            sum = sum * 31 + w[j];
        CHECK(sum == (want[i].h == 576 ? 0xca402f34u : 0x19bce369u), "picture %u: the fixed words changed, sum 0x%08x", k, sum);
    }
    /* A made-up encoder that halves the size every 6 steps: the plan is kept. */
    for (i = 0, sum = 0; i < 3000; i++) {
        uint32_t size = (uint32_t)(((i / 600) % 2 ? 90000 : 30000) >> ((qp - 14) / 6)) * (i % 30 ? 1 : 4);
        qp = j1_next_qp(qp, &beyond, size, 16666);
        sum += size;
    }
    CHECK(sum / 3000 > 14000 && sum / 3000 < 19000, "%u bytes per picture, not 16666", sum / 3000);
}

static int convert(char **v)
{
    static uint8_t b[24 << 20];
    FILE *f = fopen(v[1], "rb");
    uint32_t n = f ? (uint32_t)fread(b, 1, sizeof(b), f) : 0, k = 0;
    const uint8_t *p = b, *nal, *from;
    if (!n || rec_start(&g_r, v[4], b, n < 200 ? n : 200, atoi(v[2]), atoi(v[3])) != REC_OK)
        return puts("cannot"), 1;
    for (from = p; rec_nal(&p, b + n, &nal); from = p)
        if ((nal[0] & 31) == 1 || (nal[0] & 31) == 5)
            rec_picture(&g_r, from, (uint32_t)(p - from), (nal[0] & 31) == 5, 3000u * k++), usleep(300);
    printf("%s: %u pictures, %u lost, state %d\n", g_r.path, k, g_r.lost, rec_stop(&g_r));
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 5)
        return convert(argv);
    if (system("rm -rf build/dvr && mkdir -p build/dvr") != 0)
        return 1;
    test_words();
    test_file();
    test_card();
    test_mend();
    puts(g_fail ? "FAILED" : "dvr recorder passed");
    return g_fail != 0;
}
