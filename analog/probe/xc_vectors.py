# SPDX-License-Identifier: GPL-2.0-only
"""Emit a standalone C99 test for the XC candidate with independent integer answers."""
from pathlib import Path


def vectors():
    # Carry crosses weak -> strong -> weak twice, including a full-scale dot.
    weak = [(255, -255), (-255, 255), (3, 5), (-2, 4), (0, 0), (1, -3),
            (-8, -9), (115, -113)]
    strong = [(-32768, -32768)] * 2 + [(32767, -32768), (-1, 0),
              (4200, 4201), (-4200, -4201), (255, 256), (-256, -256)]
    prev = (3, -5)
    x, y = 0, 0
    for group in (weak, strong, weak, weak[::-1]):
        raw, out = [], []
        for j, (i, q) in enumerate(group):
            # Exercise floor rounding of odd sums of both signs.
            raw.extend([(i, q), (min(i+1, 32767), min(q+1, 32767))])
            a, b = prev
            re = ((i*a + q*b + 2**31) % 2**32 - 2**31) // 8
            im = (q*a - i*b) // 8
            if j % 2:
                out.extend([x + 2*mx + re, y + 2*my + im])
                x, y = re, im
            else:
                mx, my = re, im
            prev = i, q
        yield [(i & 65535) | ((q & 65535) << 16) for i, q in raw], out + [x, y]


def emit():
    print((Path(__file__).resolve().parents[1] / "hal/xc4500_iq.h").read_text())
    print("""/* Compile as C99. Call xc_selftest() or run main().
 * Success returns 0 and sets xc_result to 0. Failure returns 1..40,
 * ten comparisons per group: four interleaved FX,FY pairs then PX,PY.
 * Please report compiler version, CPU profile, flags and result.
 * No firmware, hardware I/O, OS calls or linker-specific addresses. */
volatile int xc_result = -1;
static volatile const uint32_t input[4][16] = {""")
    for raw, _ in vectors():
        print("    {" + ", ".join(f"0x{v:08x}U" for v in raw) + "},")
    print("};\nstatic const int32_t expected[4][10] = {")
    for _, out in vectors():
        print("    {" + ", ".join(map(str, out)) + "},")
    print("""};

int xc_selftest(void)
{
    uint32_t prev = 0xfffb0003U, s[16];
    int32_t px = 0, py = 0, fx[4], fy[4], got[10];
    int g, j;
    xc_result = -1;
    for (g = 0; g < 4; ++g) {
        for (j = 0; j < 16; ++j)
            s[j] = input[g][j];
        xc_filter8(s, &prev, &px, &py, fx, fy);
        for (j = 0; j < 4; ++j) {
            got[2*j] = fx[j];
            got[2*j+1] = fy[j];
        }
        got[8] = px;
        got[9] = py;
        for (j = 0; j < 10; ++j)
            if (got[j] != expected[g][j])
                return xc_result = 10*g + j + 1;
    }
    return xc_result = 0;
}

#ifndef XC_NO_MAIN
int main(void) { return xc_selftest(); }
#endif""")


if __name__ == "__main__":
    emit()
