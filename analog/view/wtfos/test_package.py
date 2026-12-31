#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The wtfos package: its contents, and its scripts over a made-up goggles folder. Uses made-up binaries; opkg itself is not run."""
import io
import os
import re
import shutil
import subprocess
import tarfile
import tempfile
import unittest
from pathlib import Path

import package

ELF = b"\x7fELF\x01\x01" + bytes(12) + b"\x28\x00"


class Package(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        self.files = []
        for name, mode, path in package.FILES:
            if path.parent != package.HERE:
                path = self.dir / Path(name).name
                path.write_bytes(package.KERNEL if name.endswith(".ko") else b"XCI1" if name.endswith(".img") else ELF + name.encode())
            self.files.append((name, mode, path))
        self.name, self.raw = package.package("0.1.0", self.files)
        self.root = self.dir / "root"
        for d in ("opt/etc/preload.d/dji_gls_wm150", "opt/lib", "blackbox"):
            (self.root / d).mkdir(parents=True)
        (self.root / "opt/lib/libmenu_hook.so").write_text("hook")

    @staticmethod
    def tar(raw):
        return tarfile.open(fileobj=io.BytesIO(raw), mode="r:gz")

    def part(self, name):
        return self.tar(self.tar(self.raw).extractfile(f"./{name}").read())

    def script(self, name, device="pigeon_wm170_gls", version="10.05.20.64"):
        text = self.part("control.tar.gz").extractfile(f"./{name}").read().decode()
        text = re.sub(r"(?<![\w.\"!])/(opt|blackbox)/", rf"{self.root}/\1/", text)
        fake = f"getprop() {{ case $1 in ro.product.device) echo '{device}';; dji.build.version) echo '{version}';; esac; }}\nsync() {{ :; }}\n"
        return subprocess.run(["/bin/sh", "-c", fake + text], capture_output=True, text=True)

    def test_contents(self):
        self.assertEqual(self.name, "analog-vrx_0.1.0_pigeon-glasses-v2.ipk")
        self.assertEqual([m.name for m in self.tar(self.raw)], ["./debian-binary", "./control.tar.gz", "./data.tar.gz"])
        got = {m.name[2:]: m for m in self.part("data.tar.gz")}
        for name, mode, path in self.files:
            self.assertEqual((got[name].mode, got[name].uid, got[name].size), (mode, 0, path.stat().st_size))
        self.assertEqual(got["opt/etc/preload.d/dji_gls_wm150/libanalog_view.so"].linkname, "/opt/etc/preload.d/libanalog_view.so")
        self.assertFalse([n for n in got if "menu_hook" in n or n.endswith((".ch", ".mailbox"))])
        self.assertTrue(all(m.name.split("/")[1] in ("opt", "blackbox") for m in got.values()))
        self.assertEqual(package.package("0.1.0", self.files)[1], self.raw)

    def test_commit(self):
        name, self.raw = package.package("0.0.0-12", self.files, "0123456789")
        self.assertEqual(name, "analog-vrx_0.0.0-12_pigeon-glasses-v2.ipk")
        control = self.part("control.tar.gz").extractfile("./control").read().decode()
        self.assertTrue(control.splitlines()[-1].startswith("Description: ") and control.endswith(" Commit 0123456789.\n"))
        self.assertRaises(ValueError, package.package, "0.0.0", self.files, "x\nDepends: y")

    def test_same_files_as_the_installer(self):
        text = (package.HERE / "install.sh").read_text()
        places = {p for p in re.findall(r"put \"[^\"]+\" (/\S+) \d+", text)}
        self.assertEqual(places, {"/" + name for name, _, _ in package.FILES})

    def test_refuses(self):
        for name, bad in (("analog_dma.ko", b"vermagic=5.0"), ("analog_dsp.img", b"DJI!"), ("analog_tune", b"\xcf\xfa\xed\xfe" + bytes(20))):
            path = self.dir / name
            good = path.read_bytes()
            path.write_bytes(bad)
            self.assertRaises(ValueError, package.package, "0.1.0", self.files)
            path.write_bytes(good)
        (self.dir / "analog_dsp").unlink()
        self.assertRaises(ValueError, package.package, "0.1.0", self.files)
        self.assertRaises(ValueError, package.package, "new", self.files)

    def test_other_goggles(self):
        for device, version in (("pigeon_wm150_gls", "10.05.20.64"), ("pigeon_wm170_gls", "01.00.06.06"), ("", "")):
            got = self.script("preinst", device, version)
            self.assertEqual(got.returncode, 1)
            self.assertIn("Nothing was installed", got.stdout)

    def test_running_library_is_not_overwritten(self):
        lib = self.root / "opt/etc/preload.d/libanalog_view.so"
        lib.write_text("old")
        with lib.open() as running:
            self.assertEqual(self.script("preinst").returncode, 0)
            self.assertEqual(lib.read_text(), "old")
            lib.write_text("new")                       # the worst case: written in place
            self.assertEqual(running.read(), "old")
            self.assertNotEqual(os.fstat(running.fileno()).st_ino, lib.stat().st_ino)
        self.assertEqual([p.name for p in lib.parent.iterdir() if p.is_file()], ["libanalog_view.so"])

    def test_settings(self):
        box, channel = self.root / "blackbox/analog_view.mailbox", self.root / "blackbox/analog_view.ch"
        self.assertEqual(self.script("preinst").returncode, 0)
        got = self.script("postinst")
        self.assertEqual((got.returncode, box.read_text(), channel.read_text()), (0, "auto\n", "R1\n"))
        self.assertTrue((self.root / "opt/etc/preload.d/dji_gls_wm150/libmenu_hook.so").is_symlink())
        box.write_text("snap\n")
        channel.write_text("F4 3\n")
        self.assertIn("Source snap, channel F4 3", self.script("postinst").stdout)
        self.assertEqual((box.read_text(), channel.read_text()), ("snap\n", "F4 3\n"))
        (self.root / "opt/lib/libmenu_hook.so").unlink()
        self.assertIn("missing", self.script("postinst").stdout)


if __name__ == "__main__":
    unittest.main()
