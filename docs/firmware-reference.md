# Firmware reference

This project's research is based on **DJI Goggles V2 (gl170), firmware
V01.07.0000 / build 10.05.20.64, DIY mode**. DJI's firmware is copyrighted, so
it is **not** in this repository. This page tells you how to get the same files
from your own goggles or from the firmware package you already have, and how to
check that they match the ones the research was done on.

Never open a pull request that adds DJI binaries, decrypted modules or large
disassembly listings. Short quotes inside an analysis are fine.

## 1. Goggles rootfs (Android 6)

| Item | Value |
|---|---|
| Build | `full_pigeon_wm170_gls-userdebug 6.0 MDB08M 1646 test-keys` |
| Build date | 2021-02-24 (`ro.build.date.utc=1614179673`) |
| `/system/build.prop` SHA-256 | `3d8b3d612dded6e011669e0db7b95c8b6bc7a8eed7ec01b3450ab0df05c4cad6` |

The research refers to files under `/system/bin`, `/system/lib` (for example
`libduml_hal.so`, which `analog_view` loads at runtime) and `/system/gui`.
To get your own copy (goggles rooted with [fpv.wtf](https://fpv.wtf/), `adb`
working):

```bash
mkdir -p rootfs && adb pull /system rootfs/
```

```bash
shasum -a 256 rootfs/system/build.prop
```

## 2. Radio partitions

| Partition | Block device | Content |
|---|---|---|
| `rtos` | `/dev/block/mmcblk0p19` | IM\*H image, signed (PRAK) and encrypted (TBIE), 1 module |
| `dsp` | `/dev/block/mmcblk0p21` | IM\*H image, 3 modules (CEVA X1643, XC4500 #0, XC4500 #1) |
| `cp`, `cp_2` | `/dev/block/mmcblk0p17`, `p18` | `cp.img` V01.07, identical in both (42 modules) |
| `rf_nvram`, `rf_nvram_2` | `p11`, `p12` | RF calibration, **unique to each unit, do not share** |
| `rta7_nvram` | `p13` | R7 NVRAM, unique to each unit |
| `share_info` | `p20` | empty when read |

Dump one (read-only):

```bash
adb shell "dd if=/dev/block/mmcblk0p21 of=/tmp/dsp.img bs=1M" && adb pull /tmp/dsp.img
```

Then trim each image to the length in its IM\*H header and decrypt the modules
with `dji_imah_fwsig.py` from
[o-gs/dji-firmware-tools](https://github.com/o-gs/dji-firmware-tools).
`cp.img` also ships inside the V01.07.0000 firmware package.

### Expected hashes

Images, trimmed to their IM\*H header length:

```
eafcd4eadfeb14079e0f61c9da22e5e5ac9eb331f83768a729972e0a83d5ce01  dsp.img   (3 158 848 bytes)
4e2fc9a8e6c25103a6679bc4a47ebe0b00c52f5ed897f799ace09f5841bcb9f6  rtos.img  (2 996 768 bytes)
48532e160a6467bd0b5b83e174ffb3b00f64af52c14e8400f982599cfe4c6b89  cp.img    (29 671 744 bytes)
```

Decrypted modules from `dsp.img` and `rtos.img`:

```
b8333abf10cb97003f3929e13c47403ec86c321b4846927ae99276761644b86b  dsp_X164.bin   CEVA X1643, load 0x12804000
4e8167758f80693f4f7fc42d473e3b48f71f63ac3d188fd7ce91f85e4da44172  dsp_X450.bin   CEVA XC4500 #0, load 0x12A04000
18a21a7ed83e1d3b01f1918496dd1031110dfcd9576687776c0e30c1aa7931a2  dsp_X451.bin   CEVA XC4500 #1, load 0x12C04000
1431a5222a676807c62b9c7e526377d618865f357004077773c09c174b82c6ab  rtos_RTOS.bin  Cortex-R7 RTOS, load 0xFAD94000
```

DIY-mode modules from `cp.img` (suffix `a`), the ones the radio actually runs in
DIY mode:

```
48433319754cbd9aa781604897e26285022384cdf25a617899ecdc33460946ce  cp_X164a.bin
3ff5b01e3c94a04da4ce9346b54d31b570ce6579e51a07b54f8eae6960a53835  cp_X450a.bin
c92fe09c3ca330eb837d41881823747d562c3186c14eaa2eb6a660b3e50cb8e0  cp_X451a.bin
81b1ef3bc182b098c920c017efc1dae67bdcfd0d58a8e6b4c36d7e9445130db7  cp_RTOSa.bin
0e0c92056db54e5e8ea1e6940cc68903594783b1e888730fdf61bb912e2be879  cp_PHYSa.bin
3b4962c6781287595cad3a3f2a81875bbeddf0c69a6ff6bcf9e595212169edf7  cp_RFNVa.bin
abfe06630d8b61835cffc1653eb051f11b21cbd0e4b010a284a914f822716abc  cp_SHRIa.bin
fae19f3ccedec42abec16c1e070851d5b68c2c62eddf95659993fed4c06d929b  cp_M0IMa.bin
```

## 3. Findings about these images

Certainty tags: **[C]** confirmed, **[S]** assumed (see the README).

- **[C]** `dsp.img` and `rtos.img` are builds from **2020-07-21**. In `cp.img`
  V01.07 the DIY-mode modules (`X164a`, `RTOSa`) are builds from **2020-07-03**;
  the other modes' modules are from 2021-03 to 2023-03 (`X164` 2022-08,
  `X164b` 2021-03, `X164d`/`RTOSd` 2022-12, `X164c`/`RTOSc` 2023-03). No module
  matches the `cp.img` ones byte for byte. (`date=2023-03-21` in the `cp.img`
  header is the package date, not the code date.)
- **[C]** The radio code running in DIY mode is from July 2020: a live dump of
  `0xFFFC1000` shows RTA7 `Jul 3 2020 17:23:21` and DSP `Jul 3 2020 16:57:48`,
  versions `modemarm 01.00.01.134` and `modemdsp 01.00.01.125`.
- **[C]** The `cp` and `cp_2` partitions, trimmed to the IM\*H length, have the
  same SHA-256 as `cp.img`: that is exactly what the radio loads.
- **[C]** The DSP load addresses match the unsuffixed variants in `cp.img`.
- **[S]** `dsp` and `rtos` are leftovers of an older loading scheme; current
  firmware uses `cp.img` (`cp` / `cp_2`).
