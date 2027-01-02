---
name: goggles-install
description: Install the analog viewer on DJI Goggles V2 so Analog works from the top menu after every power-on, without a computer. Use to install, update, switch between snap and auto, or uninstall the mod.
---

# Install the mod

The result lives on the goggles' user partition: the viewer, the tools, the kernel module, the DSP loader and its code. After
this the computer is not needed.

Hold the guardrails in [AGENTS.md](../../../AGENTS.md). Every `adb` step needs the human's go-ahead in this session.
**The human reboots the goggles**; ask for it and wait.

## 1. Check the goggles

```bash
adb devices
adb shell 'getprop dji.build.version; ls /opt/lib/libmenu_hook.so /opt/etc/preload.d; cat /blackbox/analog_view.mailbox /blackbox/analog_view.ch; md5sum /opt/etc/preload.d/libanalog_view.so; df /blackbox'
```

Done when one device answers, you know its firmware version, wtfos-modloader is there (`libmenu_hook.so` is part of its package) and you have noted the source,
the channel and the viewer's sum. If wtfos or modloader is missing, stop: the human installs them from [fpv.wtf](https://fpv.wtf/).

**Going back** needs the old viewer. If one is installed, save it before you replace it:

```bash
mkdir -p analog/build/before && adb pull /opt/etc/preload.d/libanalog_view.so analog/build/before/
```

## 2. Choose the mode with the human

| Source | Choose it when |
|---|---|
| `snap` | The default. Linux does all the work: heavy on the CPU, and the picture can break up |
| `auto` | Experimental. Both XC4500 DSPs do the heavy work, 60 fields/s. Writes to DSP RAM, never to flash. Tested on one pair of goggles, firmware 10.05.20.64 (V01.07.0000), NTSC |

`auto` falls back to `snap`, so both need the kernel module. On any other firmware use `snap`.

## 3. Build and test

```bash
(cd analog && make test)
FM_DECIM=4 sh analog/kmod/build.sh
sh analog/view/build.sh
```

For `auto`, also `(cd analog && make dsp-auto-test draw-view-test dvr-view-test)`. Done when `make test` exits 0 with `all passed`, the others
exit 0 with `passed`, and no build warned.

## 4. Install

```bash
sh analog/view/wtfos/install.sh          # keeps the source; add --auto to choose auto
adb shell 'echo R1 > /blackbox/analog_view.ch'     # the VTX's channel
adb shell 'echo snap > /blackbox/analog_view.mailbox'   # only if no source is chosen
```

The installer checks each copy and ends with `Installed. Video source: … Channel: …`. Done when it names both and prints no `NOTE:`.

## 5. Prove it without the computer

1. Ask the human to turn the goggles off and on, wait a minute, and open **Analog** from the top menu. Start nothing over `adb`.
2. While the picture is up:

   ```bash
   python3 -B .claude/skills/goggles-dev/health.py
   ```

3. Ask them to leave by holding Back for a second, enter again, and change the channel and return.

Done when all of these hold:

- `viewer: the installed one`
- `fields=` is near 60 (NTSC) or 50 (PAL), and the human sees a moving picture
- with `auto`: `draw=dsp`, and the log has `core #0 runs, core #1 runs`; after Back, `core #0 put back, core #1 put back`

`auto` that shows `snap` figures has fallen back: the log gives the reason. Report that as a failed `auto` install, even if the picture is fine.

## Go back or remove

- **Mode:** write `snap` to `/blackbox/analog_view.mailbox`. It counts from the next time Analog opens.
- **Old viewer:** push the saved file beside the installed one, compare sums, `mv` it over, reboot.
- **All of it:** `sh analog/view/wtfos/uninstall.sh`, reboot.
- **Goggles hang in Analog:** the human turns them off, which clears the DSP code. Write `snap` before Analog is opened again.
