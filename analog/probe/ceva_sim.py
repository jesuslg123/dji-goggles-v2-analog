# SPDX-License-Identifier: GPL-2.0-only
"""Compare TRACE32 CEVA simulator profiles with a synthetic add and two NOPs."""
import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


def probe(root, cpu, pc):
    binary = root / "bin/macosx64/t32mceva-qt.app/Contents/MacOS/t32mceva-qt"
    with TemporaryDirectory(prefix="cevacheck-", dir="/tmp") as tmp:
        work = Path(tmp)
        config = work / "sim.t32"
        config.write_text(f"""OS=
SYS={root}
TMP={work}
ID=T32XCOFF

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
Register.Set A0 0x11
Register.Set A1 0x22
Register.Set PC 0x{pc:x}
Data.Set P:0x100 %Byte 0x10 0x10 0x3c 0xa0 0x3c 0xa0 0x3c 0xa0
PRinTer.FILE "{work}/decode.txt" ASCII
WinPrint.Data.List P:0x100--0x106
REPEAT 3.
(
 Step.Asm
 WAIT 0.1s
)
WRITE #1 Register(PC) " " Register(A0) " " Register(A1)
CLOSE #1
QUIT
failed:
ON ERROR inherit
WRITE #1 "ERROR"
CLOSE #1
QUIT
""")
        subprocess.run([binary, "-c", config, "-s", script], cwd=work,
                       timeout=20, check=True)
        result = (work / "result.log").read_text().splitlines()
        if len(result) != 2 or result[0] != cpu or result[1] == "ERROR":
            raise RuntimeError(result)
        listing = (work / "decode.txt").read_text()
        mnemonic = "add" if pc == 0x100 else "nop"
        line = next(s for s in listing.splitlines() if f"P:{pc:08X}" in s)
        if mnemonic not in line.lower():
            raise RuntimeError(line)
        actual = tuple(int(x, 16) for x in result[1].split())
        expected = (pc + 6, 0x33 if pc == 0x100 else 0x11, 0x22)
        print(cpu, line.strip(), "=> PC A0 A1", result[1],
              "PASS" if actual == expected else "UNCONFIRMED", flush=True)
        return actual == expected


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("system", type=Path, help="TRACE32 files directory on macOS")
    root = parser.parse_args().system.resolve(strict=True)
    results = [probe(root, cpu, pc) for cpu in ("CEVA-X1622", "CEVA-X1643", "CEVA-XC4500")
               for pc in (0x100, 0x102)]
    raise SystemExit(0 if all(results) else 1)
