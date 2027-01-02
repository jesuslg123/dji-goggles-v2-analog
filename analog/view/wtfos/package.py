#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pack the built viewer as a wtfos package. usage: package.py VERSION [OUTPUT_DIRECTORY] [--commit ID]

Build first: `FM_DECIM=4 sh analog/kmod/build.sh` and `sh analog/view/build.sh`. An .ipk is a gzipped tar with three files:
debian-binary, control.tar.gz and data.tar.gz. The same input always gives the same bytes. Touches no goggles.
"""
import argparse
import gzip
import io
import re
import sys
import tarfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
DIST, BUILD = HERE.parent / "dist", HERE.parent.parent / "build"
KERNEL = b"vermagic=4.9.130-rt125-647248-g7084ccf23c3c "
PRELOAD = "opt/etc/preload.d"
# Place on the goggles, mode, file here. The same places as install.sh, except the settings.
FILES = [(f"{PRELOAD}/libanalog_view.so", 0o755, DIST / "libanalog_view.so"),
         ("opt/share/applications/analog-vrx.desktop", 0o644, HERE / "analog-vrx.desktop"),
         ("opt/etc/init.d/S99analog_dma", 0o755, HERE / "S99analog_dma"),
         ("blackbox/analog_tune", 0o755, DIST / "analog_tune"),
         ("blackbox/stream_consumer", 0o755, DIST / "stream_consumer"),
         ("blackbox/analog_dsp", 0o755, DIST / "analog_dsp"),
         ("blackbox/analog_dsp.img", 0o644, DIST / "analog_dsp.img"),
         ("blackbox/analog_dsp_big.img", 0o644, DIST / "analog_dsp_big.img"),
         ("blackbox/analog_dma.ko", 0o644, BUILD / "analog_dma.ko")]
LINKS = [(f"{PRELOAD}/dji_gls_wm150/libanalog_view.so", f"/{PRELOAD}/libanalog_view.so")]


def packed(entries):
    """A gzipped tar of [(name, mode, bytes)], or a link when the mode is None. Folders come before what they hold."""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.GNU_FORMAT) as tar:
        made = set()
        for name, mode, data in entries:
            for parent in reversed(Path(name).parents[:-1]):
                if parent not in made:
                    made.add(parent)
                    info = tarfile.TarInfo(f"./{parent}")
                    info.type, info.mode = tarfile.DIRTYPE, 0o755
                    tar.addfile(info)
            info = tarfile.TarInfo(f"./{name}")
            if mode is None:
                info.type, info.linkname, info.mode = tarfile.SYMTYPE, data, 0o777
                tar.addfile(info)
            else:
                info.mode, info.size = mode, len(data)
                tar.addfile(info, io.BytesIO(data))
    return gzip.compress(raw.getvalue(), mtime=0)


def package(version, files=FILES, commit=None):
    """(file name, bytes). The commit goes into the description, so that the goggles can tell what they run."""
    if commit and not re.fullmatch(r"[0-9a-f]{7,40}", commit):
        raise ValueError(f"not a commit: {commit}")
    if not re.fullmatch(r"\d+(\.\d+)*(-\d+)?", version):
        raise ValueError(f"not a version: {version}")
    missing = [str(path) for _, _, path in files if not path.is_file()]
    if missing:
        raise ValueError("not built: " + ", ".join(missing))
    data = [(name, mode, path.read_bytes()) for name, mode, path in files]
    for name, _, content in data:
        if name.endswith(".ko") and KERNEL not in content:
            raise ValueError(f"{name} is not for the goggles' kernel")
        if name.endswith((".so", "analog_tune", "stream_consumer", "analog_dsp")) and content[:6] + content[18:20] != b"\x7fELF\x01\x01\x28\x00":
            raise ValueError(f"{name} is not a 32-bit ARM program")
        if name.endswith(".img") and content[:4] != b"XCI2":
            raise ValueError(f"{name} is not our DSP code")
    data += [(name, None, target) for name, target in LINKS]
    control = (HERE / "ipk/control").read_text().replace("@VERSION@", version)
    if commit:
        control = control.rstrip("\n") + f" Commit {commit}.\n"
    scripts = [("control", 0o644, control.encode())] + [(n, 0o755, (HERE / "ipk" / n).read_bytes()) for n in ("preinst", "postinst")]
    name = "_".join(re.search(rf"^{k}: (.*)$", control, re.M)[1] for k in ("Package", "Version", "Architecture")) + ".ipk"
    return name, packed([("debian-binary", 0o644, b"2.0\n"), ("control.tar.gz", 0o644, packed(scripts)),
                         ("data.tar.gz", 0o644, packed(data))])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("version")
    ap.add_argument("out", nargs="?", default=DIST, type=Path)
    ap.add_argument("--commit")
    args = ap.parse_args()
    try:
        name, raw = package(args.version, commit=args.commit)
    except ValueError as e:
        sys.exit(str(e))
    out = args.out / name
    out.write_bytes(raw)
    print(f"{out}  {len(raw)} bytes")


if __name__ == "__main__":
    main()
