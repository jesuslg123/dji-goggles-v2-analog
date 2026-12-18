/* SPDX-License-Identifier: GPL-2.0-only */
/* Link against the isolated freestanding entry and FM postprocessor. */
#include <assert.h>
#include "analog_neon.h"

void xc_prepare(struct fm_neon_state *, const uint32_t *, int, uint32_t *);
void xc_finish(struct fm_neon_state *, const uint32_t *, const uint32_t *, int16_t *, int8_t *);

int main(void)
{
    struct fm_neon_state st = {0};
    uint32_t first = 0x1234abcd, entry[24], hist[16], data[128] = {0};
    int16_t q[64];
    int8_t bytes[64];
    for (unsigned j = 0; j < 16; ++j) hist[j] = 100+j;
    xc_prepare(&st, &first, 1, entry);
    for (unsigned j = 0; j < 8; ++j) {
        assert(entry[j] == 1 && entry[8+j] == first && entry[16+j] == 0);
    }
    const unsigned energy[] = {1100, 1099, 1900, 1901, 1901};
    for (unsigned n = 0; n < 5; ++n) {
        data[8] = energy[n];
        xc_finish(&st, data, hist, q, bytes);
        assert(st.dead == (n == 1 || n == 2));
        for (unsigned j = 0; j < 64; ++j) {
            assert(q[j] == ((n && n < 4) ? -32768 : 0));
            assert(bytes[j] == ((n && n < 4) ? -128 : 0));
        }
    }
    assert(st.n_dead == 128);
    xc_prepare(&st, &first, 0, entry);
    for (unsigned j = 0; j < 8; ++j)
        assert(entry[8+j] == 107 && entry[16+j] == 114+(j&1));

    xc_prepare(&st, &first, 1, entry);
    data[0] = 384;
    data[8] = 1100;
    data[1] = 8000;
    data[9] = 7; /* hold the prior angle */
    data[2] = 9000;
    data[10] = 8; /* accepted, isolated spike */
    data[3] = 384;
    data[11] = 8;
    xc_finish(&st, data, hist, q, bytes);
    assert(q[0] == 0 && st.last_ang == 384);
    for (unsigned j = 1; j < 64; ++j) assert(q[j] == 384 && bytes[j] == 2);
    return 0;
}
