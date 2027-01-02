---
name: goggles-package
description: Make the analog viewer's wtfos package (.ipk) and install, update or remove it on DJI Goggles V2 with opkg. Use to get a pull request's package, build or release one, or for goggles that have or should get the package instead of install.sh.
---

# The wtfos package

One `.ipk` holds all that `install.sh` copies. `analog/view/wtfos/package.py` packs it; `opkg`, on the goggles, installs it.

Hold the guardrails in [AGENTS.md](../../../AGENTS.md). Getting the package touches no goggles. Every `adb` step needs the human's go-ahead
in this session, and **the human turns the goggles off and on**.

**[?] No package has been installed on goggles yet.** The first run of part 2 is a test: keep the full output of `opkg`, and write the result
in [wtfos/README.md](../../../analog/view/wtfos/README.md).

## 1. Get it

GitHub makes the package ([package.yml](../../../.github/workflows/package.yml)); the `.ipk` stays out of git.

| Wanted | How | Version |
|---|---|---|
| A pull request | the comment that begins with "Package for the goggles", renewed at every push; kept for 30 days | `0.0.0-N`, N higher at every run |
| A release | part 4 | the tag's |
| Something not pushed | by hand, below | your choice, as `0.0.0-1` |

A pull request is built joined with its base branch, and only where that branch or its own has `package.yml` and `package.py`.

```bash
gh pr view NUMBER --comments
gh api repos/OWNER/REPO/actions/artifacts/ID/zip > analog/view/dist/analog-vrx_0.0.0-N_pigeon-glasses-v2.ipk    # ID ends the comment's link
```

It is the `.ipk` itself, in spite of the `zip` in the address; `gh run download` wants a zip and fails. Compare its md5 with the comment's.

By hand:

```bash
(cd analog && make test && make dsp-auto-test draw-view-test dvr-view-test)
python3 -B analog/view/wtfos/test_package.py
FM_DECIM=4 sh analog/kmod/build.sh       # 4 is the rate at which the goggles were tested
sh analog/view/build.sh
python3 -B analog/view/wtfos/package.py 0.0.0-1 --commit "$(git rev-parse HEAD)"
```

Done when you have the `.ipk` in `analog/view/dist/`, and the commit and the md5 of `libanalog_view.so` and `analog_dsp.img`: the comment, the release or
`md5sum` gives them, and they show later which code runs. By hand, also every test passed and no build warned.

A file added to `install.sh` goes into `FILES` of `package.py` too; `test_package.py` fails until both agree.

## 2. Install or update it

```bash
IPK=analog-vrx_0.2.0_pigeon-glasses-v2.ipk
```

1. **Check the goggles:**

   ```bash
   adb devices
   adb shell 'getprop ro.product.device; getprop dji.build.version; ls /opt/lib/libmenu_hook.so; cat /blackbox/analog_view.mailbox /blackbox/analog_view.ch; /opt/bin/opkg print-architecture; /opt/bin/opkg list-installed | grep -E "analog-vrx|modloader"; df /blackbox'
   ```

   Go on only with one device, `pigeon_wm170_gls`, `10.05.20.64`, `pigeon-glasses-v2` among the architectures, and `wtfos-modloader` installed.
   Other firmware: stop. The package refuses it because its radio and DSP addresses belong to this one.
2. **Save what is there**, if a viewer is installed. For a viewer from a package, its old `.ipk` is the copy; otherwise:

   ```bash
   mkdir -p analog/build/before
   for f in /opt/etc/preload.d/libanalog_view.so /blackbox/analog_dsp /blackbox/analog_dsp.img /blackbox/analog_dma.ko /blackbox/analog_tune /blackbox/stream_consumer; do adb pull $f analog/build/before/; done
   ```

3. **Copy and compare.** Both sums must be equal:

   ```bash
   adb push analog/view/dist/$IPK /tmp/ && adb shell md5sum /tmp/$IPK
   md5sum analog/view/dist/$IPK || md5 -r analog/view/dist/$IPK
   ```

4. **Install**, with Analog closed:

   ```bash
   adb shell "/opt/bin/opkg install /tmp/$IPK"
   ```

   [S] Where `install.sh` was used before, `opkg` stops because the files exist already. If all the files it names are the ones of step 2,
   `analog-vrx.desktop`, `S99analog_dma` or the viewer's link, repeat once with `--force-overwrite`. For any other file, or another error, stop
   and show it to the human.
5. **Check:**

   ```bash
   adb shell "/opt/bin/opkg status analog-vrx; md5sum /opt/etc/preload.d/libanalog_view.so /blackbox/analog_dsp.img; cat /blackbox/analog_view.mailbox /blackbox/analog_view.ch; rm /tmp/$IPK; sync"
   ```

   Done when the status says `installed` with the new version, and the sums are those of part 1. Source and channel are the ones from
   before, or `auto` and `R1` on goggles without any.
6. **Off and on.** Ask the human for it, not for a plain reboot: old DSP code would stay in RAM. Then prove it with step 5 of
   [goggles-install](../goggles-install/SKILL.md): menu, moving picture, health, leaving and entering, channel.

## 3. Go back or remove

- **Older package**, or a pull request's over a release: `opkg install --force-downgrade` with its `.ipk`, then off and on.
- **Remove:** `adb shell '/opt/bin/opkg remove analog-vrx'`, then off and on. Source, channel and log stay in `/blackbox`.
- **One way at a time:** goggles with the package are updated and cleaned with `opkg`, not with `install.sh` or `uninstall.sh`, which
  would leave its records wrong.
- **Goggles hang in Analog:** the human turns them off, which clears the DSP code. Write `snap` to `/blackbox/analog_view.mailbox` before opening it again.

## 4. Release

Only when the human asks, with the version they chose, and from `main`:

```bash
git fetch origin && git tag v0.2.0 origin/main && git push origin v0.2.0
```

`origin` must be the repository that the human named. GitHub then runs all tests and makes the release; done when it holds the `.ipk`. A tag that is not on `main`
or not like `v1.2.3` fails.

fpv.wtf lists packages from the releases of a **public** GitHub project, after a pull request to
[its repository](https://github.com/fpv-wtf/opkg-repo#adding-your-package). Before that, the package must have passed part 2 on goggles.
