## What and why

<!-- The problem, and what this change does about it. Link issues with "Fixes #123". -->

## How it was checked

- [ ] `cd analog && make test` passes
- [ ] `analog/kmod` and `analog/view` still build (if touched)
- [ ] Tested on goggles: <!-- firmware, VTX, channel, camera, what you saw / stats -->

## Checklist

- [ ] Receive-only: no transmit paths, no AMT commands
- [ ] No DJI binaries, decrypted modules or unit-specific data added
- [ ] New files carry `SPDX-License-Identifier: GPL-2.0-only`
