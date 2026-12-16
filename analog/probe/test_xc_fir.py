# SPDX-License-Identifier: GPL-2.0-only
"""Compile generated FIRs for synthetic register layouts against xc_filter8."""
import os
from pathlib import Path
import random
import shlex
import subprocess
from tempfile import TemporaryDirectory
import unittest

from test_xc_observe import synthetic
from xc_fir import generate
from xc_observe import worksheet


HARNESS = r"""
#include "xc4500_iq.h"
#include "generated.h"
#include <stdio.h>
static uint32_t seed = 41;
static uint32_t next_word(void)
{
    seed = seed * 1664525U + 1013904223U;
    return seed;
}
int main(void)
{
    const unsigned order[16] = {ORDER};
    uint32_t ref = 0xfffb0003U, prior = ref;
    int32_t px = 0, py = 0, rx = 0, ry = 0;
    for (unsigned n = 0; n < 4096; n++) {
        uint32_t raw[16];
        int32_t p[16], reg[16], fx[4], fy[4], x[4], y[4];
        if (n % 97 == 0) {
            ref = prior = next_word();
            px = py = rx = ry = 0;
        }
        for (unsigned j = 0; j < 16; ++j) {
            uint32_t v = next_word();
            if (n % 5 == 0) v &= 0x007f007fU;
            if (n % 5 == 1) v = 0x80008000U;
            raw[j] = v;
        }
        xc_filter8(raw, &ref, &rx, &ry, x, y);
        for (unsigned j = 0; j < 8; ++j) {
            uint32_t a = raw[2*j], b = raw[2*j+1];
            int32_t i = ((int16_t)a + (int16_t)b) >> 1;
            int32_t q = ((int16_t)(a >> 16) + (int16_t)(b >> 16)) >> 1;
            int32_t u = (int16_t)prior, v = (int16_t)(prior >> 16);
            p[2*j] = (int32_t)((int64_t)i*u + (int64_t)q*v);
            p[2*j+1] = q*u - i*v;
            prior = ((uint32_t)q << 16) | (uint16_t)i;
        }
        for (unsigned j = 0; j < 16; ++j) reg[j] = p[order[j]];
        xc_register_fir(reg, reg+8, &px, &py, fx, fy);
        if (px != rx || py != ry || prior != ref) return 1;
        for (unsigned j = 0; j < 4; ++j)
            if (fx[j] != x[j] || fy[j] != y[j]) return 2;
    }
    return 0;
}
"""


class Fir(unittest.TestCase):
    def test_incompatible(self):
        for sheet in (worksheet(), synthetic("sat32"), synthetic("high16"),
                      synthetic(reverse=True), synthetic(acc=True)):
            with self.assertRaises(ValueError):
                generate(sheet)

    def test_layouts(self):
        hal = Path(__file__).resolve().parents[1] / "hal"
        rng = random.Random(4500)
        for order in (list(range(16)), list(range(0,16,2))+list(range(1,16,2)),
                      rng.sample(range(16), 16)):
            sheet = synthetic()
            for row in sheet["cases"]:
                pairs = zip(reversed(row["vi8_after"]), reversed(row["vi9_after"]))
                flat = [value for pair in pairs for value in pair]
                row["vi8_after"] = [flat[k] for k in order[:8]]
                row["vi9_after"] = [flat[k] for k in order[8:]]
            with TemporaryDirectory() as tmp:
                work = Path(tmp)
                (work / "generated.h").write_text(generate(sheet))
                (work / "test.c").write_text(HARNESS.replace("ORDER", ",".join(map(str, order))))
                cc = shlex.split(os.environ.get("CC", "cc"))
                subprocess.run(cc + ["-std=c99", "-O2", "-I", str(hal), "test.c",
                                     "-o", "test"], cwd=work, check=True)
                subprocess.run([work / "test"], cwd=work, check=True)


if __name__ == "__main__":
    unittest.main()
