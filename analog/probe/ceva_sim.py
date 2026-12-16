# SPDX-License-Identifier: GPL-2.0-only
"""Compare TRACE32 CEVA simulator profiles with a synthetic add and two NOPs."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from random import Random
import subprocess
from tempfile import TemporaryDirectory


def simulate(root, cpu, body):
    binary = root / "bin/macosx64/t32mceva-qt.app/Contents/MacOS/t32mceva-qt"
    with TemporaryDirectory(prefix="cevacheck-", dir="/tmp") as tmp:
        work = Path(tmp)
        config = work / "sim.t32"
        config.write_text(f"""OS=
SYS={root}
TMP={work}
ID=XC{work.name[-6:]}

PBI=SIM

SCREEN=
INVISIBLE

""")
        script = work / "test.cmm"
        script.write_text(f"""ON ERROR GOTO failed
OPEN #1 "{work}/result.log" /Create
SYStem.CPU {cpu}
SYStem.Up
WRITE #1 CPU()
PRinTer.FILE "{work}/decode.txt" ASCII
{body}
CLOSE #1
QUIT
failed:
ON ERROR inherit
WRITE #1 "ERROR"
CLOSE #1
QUIT
""")
        subprocess.run([binary, "-c", config, "-s", script], cwd=work,
                       timeout=45, check=True)
        result = (work / "result.log").read_text().splitlines()
        if not result or result[0] != cpu or "ERROR" in result:
            raise RuntimeError(result)
        return result[1:], (work / "decode.txt").read_text()


def probe(root, cpu, pc, base=0x100):
    result, listing = simulate(root, cpu, f"""Register.Set A0 0x11
Register.Set A1 0x22
Register.Set PC 0x{pc:x}
Data.Set P:0x{base:x} %Byte 0x10 0x10 0x3c 0xa0 0x3c 0xa0 0x3c 0xa0
WinPrint.Data.List P:0x{base:x}--0x{base + 6:x}
REPEAT 3.
(
 Step.Asm
 WAIT 0.1s
)
WRITE #1 Register(PC) " " Register(A0) " " Register(A1)
""")
    if len(result) != 1:
        raise RuntimeError(result)
    mnemonic = "add" if pc == base else "nop"
    line = next(s for s in listing.splitlines() if f"P:{pc:08X}" in s)
    if mnemonic not in line.lower():
        raise RuntimeError(line)
    actual = tuple(int(x, 16) for x in result[0].split())
    expected = (pc + 6, 0x33 if pc == base else 0x11, 0x22)
    print(cpu, line.strip(), "=> PC A0 A1", result[0],
          "PASS" if actual == expected else "UNCONFIRMED", flush=True)
    return actual == expected


def vector_steps(root):
    """Check decoding and single-step PC only, never infer vector results."""
    # Synthetic packet forms from sparrow2-dsp-notes/examples/packet.py.
    cases = (
        ("bff40034", "vb.vmovi #0xfffffff4,vc0"),
        ("d6ad0b1838e0", "va.vmpyxp{8op,conj} vi10[0],vi11[0],vi8[0]"),
        ("d6a50b183860", "va.vmpyx{8op,conj} vi10[0],vi11[0],vi8[0],vi0[0]"),
        ("d6950b0838e8", "va.vmacx{8op,conj} vi10[0],vi11[0],vo0[0],vo2[0]"),
        ("1010", "s.add"),
    )
    advanced = []
    for packet, expected in cases:
        data = " ".join(f"0x{b:02x}" for b in bytes.fromhex(packet + "3ca03ca0"))
        end = 0x100 + len(packet) // 2
        result, listing = simulate(root, "CEVA-XC4500", f"""Data.Set P:0x100 %Byte {data}
WinPrint.Data.List P:0x100--0x{end+2:x}
Register.Set PC 0x100
WRITE #1 Register(PC)
Step.Asm
WAIT 0.1s
WRITE #1 Register(PC)
""")
        line = next(s for s in listing.splitlines() if "P:00000100" in s)
        if (packet not in line.lower() or expected not in " ".join(line.lower().split())
                or not any(f"P:{end:08X}" in s and "sq.nop" in s.lower()
                           for s in listing.splitlines())):
            raise RuntimeError(listing)
        before, after = (int(value, 16) for value in result)
        advanced.append(before == 0x100 and after == end)
        print(line.strip(), f"PC {before:#x} -> {after:#x}, expected {end:#x}",
              "ADVANCED" if advanced[-1] else "UNCONFIRMED", flush=True)
    return all(advanced)


def dot_test(root):
    """Test the real part of conj(previous IQ) * current IQ, before scaling."""
    # Synthetic arithmetic only. See docs/ceva-offload.md §32 for provenance.
    body = ["""Data.Set P:0x100 %Byte 0x89 0xd8 0x04 0x10 0x89 0xd8 0x05 0x32 0x3c 0xa0 0x3c 0xa0 0x10 0x54 0x3c 0xa0
WinPrint.Data.List P:0x100--0x10e"""]
    rng = Random(1643)
    cases = [(3, 5, -2, 4), (0, 0, 0, 0), (-32768,) * 4, (32767,) * 4,
             (-32768, 32767, -32768, 32767), (32767, 1, -32768, 1)]
    cases.extend(tuple(rng.randrange(-32768, 32768) for _ in range(4)) for _ in range(58))
    # Keep traces short and isolate simulator state between batches.
    def run_batch(batch):
        commands = body.copy()
        for values in batch:
            for i, x in enumerate(values):
                commands.append(f"Register.Set A{i} 0x{x & 0xffff:04x}0000")
            commands.append("""Register.Set A4 0
Register.Set A5 0
Register.Set PC 0x100
Step.Asm 6.
WRITE #1 Register(PC) " " Register(A4) " " Register(A5)""")
        result, listing = simulate(root, "CEVA-X1643", "\n".join(commands))
        if len(result) != len(batch) or listing.count("A.M0.mpy") != 2 or "A.S.add" not in listing:
            raise RuntimeError((listing, len(result)))
        return result

    batches = [cases[i:i + 4] for i in range(0, len(cases), 4)]
    with ThreadPoolExecutor(max_workers=3) as pool:
        result = [line for batch in pool.map(run_batch, batches) for line in batch]
    mask = (1 << 40) - 1
    for (i0, i1, q0, q1), line in zip(cases, result):
        expected = (0x110, (i0 * i1 + q0 * q1) & mask, (q0 * q1) & mask)
        actual = tuple(int(v, 16) for v in line.split())
        if actual != expected:
            raise RuntimeError(((i0, i1, q0, q1), actual, expected))
    print(f"X1643 signed dot products: {len(cases)} passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("system", type=Path, help="TRACE32 files directory on macOS")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--address-control", action="store_true",
                      help="compare two synthetic SIM program addresses on X1643 and XC4500")
    mode.add_argument("--vector-steps", action="store_true",
                      help="check XC4500 vector decoding and PC movement only")
    mode.add_argument("--dot", action="store_true", help="test signed IQ dot products on X1643")
    args = parser.parse_args()
    root = args.system.resolve(strict=True)
    if args.vector_steps:
        raise SystemExit(0 if vector_steps(root) else 1)
    if args.dot:
        dot_test(root)
        raise SystemExit(0)
    if args.address_control:
        results = [probe(root, cpu, base, base) for cpu in ("CEVA-X1643", "CEVA-XC4500")
                   for base in (0x100, 0x10000100)]
    else:
        results = [probe(root, cpu, pc) for cpu in ("CEVA-X1622", "CEVA-X1643", "CEVA-XC4500")
                   for pc in (0x100, 0x102)]
    raise SystemExit(0 if all(results) else 1)
