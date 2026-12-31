# SPDX-License-Identifier: GPL-2.0-only
"""Generate and validate synthetic vpermutew observation sheets."""
import argparse
import json
from pathlib import Path

from xc_route import NAMES, lower, permute, routes


def worksheet():
    # Every halfword differs, including low vs high within one word.
    source = [f"{0x8100+j:04x}{0x1200+j:04x}" for j in range(8)]
    cases = []
    for name, indices in routes(NAMES).items():
        cfg, _, ops, _ = lower(indices)
        if not ops:
            continue
        for seeded in (False, True):
            cases.append({"id": f"{name}-{'seeded' if seeded else 'zero'}",
                          "vi1": source,
                          "vi8": [f"{cfg & 0xffffffff:08x}", f"{cfg >> 32:08x}"] + ["00000000"]*6,
                          "vi3_before": ["deadbeef" if seeded else "00000000"]*8,
                          "vi3_after": None})
    return {"instruction": permute(1, 3)[1],
            "instructions": [
                "Use an XC4500 simulator. Each array lists 32-bit hex words in increasing lane order.",
                "Set vi1, vi8 and vi3_before for each independent run. Execute the instruction once.",
                "After writeback replace vi3_after with eight 8-digit hex strings. Include simulator version.",
                "Use synthetic inputs only. No firmware or memory dumps needed."],
            "simulator": "", "cases": cases}


def check(sheet):
    ref = worksheet()
    if not isinstance(sheet, dict) or sheet.get("instruction") != ref["instruction"]:
        raise ValueError("unexpected instruction")
    rows = sheet.get("cases")
    if not isinstance(rows, list) or len(rows) != len(ref["cases"]):
        raise ValueError("incomplete case set")
    selectors = routes(NAMES)
    for row, expected in zip(rows, ref["cases"]):
        if not isinstance(row, dict) or any(row.get(k) != v for k, v in expected.items()
                                            if k != "vi3_after"):
            raise ValueError(f"case changed: {expected['id']}")
        output = row.get("vi3_after")
        if not isinstance(output, list) or len(output) != 8:
            raise ValueError(f"{row['id']} needs eight vi3_after words")
        indices = selectors[row["id"].split("-")[0]]
        for j, (word, index) in enumerate(zip(output, indices)):
            if not isinstance(word, str) or word.lower() != expected["vi1"][index % 8]:
                raise ValueError(f"{row['id']} mismatch at word {j}")
    return len(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("observations", type=Path, nargs="?")
    args = parser.parse_args()
    if args.observations is None:
        print(json.dumps(worksheet(), indent=2))
    else:
        try:
            count = check(json.loads(args.observations.read_text()))
        except (OSError, ValueError) as exc:
            parser.error(str(exc))
        print(f"{count} observations match the proposed selector packing")
