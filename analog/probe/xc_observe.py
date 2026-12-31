# SPDX-License-Identifier: GPL-2.0-only
"""Generate a simulator worksheet or classify its observed XC4500 products."""
import argparse
from itertools import product
import json
from pathlib import Path

from xc_products import packet

MASK = 0xffffffff
# Chronological IQ pairs. Each group includes the carried previous sample.
GROUPS = (
    [(3, -5), (-2, 4), (7, 11), (-9, 8), (13, -17), (115, 3),
     (-255, 254), (1, -3), (0, 0)],
    [(-32768, -32768), (-32768, -32768), (32767, -32768), (18341, 537),
     (-119, 4200), (257, -256), (32767, 32767), (-32768, 0), (1, -1)],
    [(17, 91), (-127, 5), (4200, 4201), (-4200, -4201), (255, 256),
     (-256, -256), (32766, -17), (-291, 907), (1921, -37)],
)
NAMES = [f"{part}{j}" for j in range(8) for part in ("re", "im")]


def words(values):
    return [f"{v & MASK:08x}" for v in values]


def inputs(pairs):
    return words((i & 65535) | (q << 16) for i, q in pairs)


def worksheet():
    _, instruction = packet(10, 11, 8, 9)
    sheet = {
        "instruction": instruction,
        "instructions": [
            "XC4500 simulator only. Run each case independently with the same arithmetic modes.",
            "Set each register to eight 32-bit hex words in increasing lane order, I low and Q high.",
            "Execute the indicated operation once. Wait for writeback before reading both outputs.",
            "Replace nulls with eight hex strings per output in the same order, without 0x.",
            "Fill simulator and modes. Return only this JSON. No firmware or memory dumps needed.",
        ],
        "simulator": "", "modes": "", "cases": [],
    }
    for j, group in enumerate(GROUPS):
        for seeded in (False, True):
            seed = [0x1020304 * k for k in range(1, 17)] if seeded else [0]*16
            sheet["cases"].append({
                "id": f"{j}-{'seeded' if seeded else 'zero'}",
                "vi10": inputs(group[1:]), "vi11": inputs(group[:-1]),
                "vi8_before": words(seed[:8]), "vi9_before": words(seed[8:]),
                "vi8_after": None, "vi9_after": None,
            })
    return sheet


def model(group, sign, mode):
    result = []
    for (a, b), (i, q) in zip(group, group[1:]):
        for value in (i*a + q*b, sign*(q*a - i*b)):
            if mode == "sat32":
                value = min(2**31-1, max(-2**31, value))
            elif mode == "high16":
                value >>= 16
            result.append(value & MASK)
    return result


def registers(row, when):
    values = []
    for reg in ("vi8", "vi9"):
        data = row.get(f"{reg}_{when}")
        if not isinstance(data, list) or len(data) != 8:
            raise ValueError(f"{row['id']} needs eight {reg}_{when} words")
        for word in data:
            if not isinstance(word, str) or not 1 <= len(word) <= 8 or any(
                    ch not in "0123456789abcdefABCDEF" for ch in word):
                raise ValueError(f"invalid hex word {word!r}")
            values.append(int(word, 16))
    return values


def classify(sheet):
    ref = worksheet()
    if not isinstance(sheet, dict) or sheet.get("instruction") != ref["instruction"]:
        raise ValueError("unexpected instruction")
    rows = sheet.get("cases")
    if not isinstance(rows, list) or len(rows) != len(ref["cases"]):
        raise ValueError("expected six ordered cases")
    for row, expected in zip(rows, ref["cases"]):
        if not isinstance(row, dict) or any(row.get(k) != v for k, v in expected.items()
                                            if not k.endswith("_after")):
            raise ValueError(f"modified inputs or ordering at {expected['id']}")
    after = [registers(row, "after") for row in rows]
    before = [registers(row, "before") for row in rows]
    # Identify each output word by its values over all six runs, independent
    # of whether the two registers hold halves, even/odd or real/imaginary.
    matches = []
    for sign, mode, acc in product((1, -1), ("wrap32", "sat32", "high16"), (False, True)):
        columns = list(zip(*(model(g, sign, mode) for g in GROUPS for _ in range(2))))
        if len(set(columns)) != 16:
            raise ValueError("ambiguous input signatures")
        observed = zip(*[[(v - (b if acc else 0)) & MASK for v, b in zip(out, init)]
                         for out, init in zip(after, before)])
        mapping = [columns.index(col) for col in observed if col in columns]
        if len(set(mapping)) == 16:
            matches.append((mode, sign, acc, [NAMES[k] for k in mapping]))
    return matches


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("observations", type=Path, nargs="?", help="completed JSON worksheet")
    args = parser.parse_args()
    if not args.observations:
        print(json.dumps(worksheet(), indent=2))
    else:
        try:
            sheet = json.loads(args.observations.read_text())
            matches = classify(sheet)
        except (ValueError, OSError) as exc:
            parser.error(str(exc))
        if len(matches) != 1:
            raise SystemExit("Unconfirmed: no unique arithmetic and lane mapping")
        mode, sign, acc, layout = matches[0]
        print(f"{mode}, imaginary sign {sign:+d}, additive accumulation {acc}")
        print("vi8", *layout[:8])
        print("vi9", *layout[8:])
        if (mode, sign, acc) != ("wrap32", 1, False):
            raise SystemExit("Observed behavior differs from Watch /4")
