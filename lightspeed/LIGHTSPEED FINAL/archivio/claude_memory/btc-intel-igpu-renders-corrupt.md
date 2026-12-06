---
name: btc-intel-igpu-renders-corrupt
description: "btc's Intel iGPU corrupts the framebuffer; the RTX 3080 renders clean — open decision"
metadata: 
  node_type: memory
  type: project
  originSessionId: af4cb36a-564f-4a8a-9fb1-982f997fa66c
  modified: 2026-08-30T15:21:51.443Z
---

Measured on btc 2026-08-30. When GNOME renders through
**`Mesa Intel(R) HD Graphics (HSW GT1)`** (the Haswell-ULT iGPU, PCI 00:02.0), the whole
desktop is covered in fine uniform speckle — light pixels on dark areas and the reverse.
Switching the renderer to the **RTX 3080** produces a perfectly clean image.

**The corruption is in the framebuffer, not the display link.** It appeared identically in
four independent paths: monitor on the Intel HDMI, monitor on the 3080's HDMI, the AnyDesk
session, and an `ffmpeg x11grab` screenshot captured digitally on the machine. A bad cable
or an HDMI bandwidth limit cannot reach a digital capture. Proof images kept at
`/srv/condivisa/shot.png` (Intel, dirty) and `shot2.png` (NVIDIA, clean).

Associated symptom: `libEGL warning: DRI3 error: Could not get DRI3 device`. There is **not
one `i915` error in dmesg** — the chip draws badly without complaining, which fits a tired
2013 part more than a driver bug.

**The conflict to resolve.** Willy's stated wish is *"le gpu le voglio libere, lavoriamo su
hd della scheda madre"* — display from the motherboard, GPUs free for CUDA. But the
motherboard graphics is the half that draws wrong. Facts he needs for the decision:
`prime-select intel` blacklists the nvidia modules and would kill CUDA, so it is not an
option; `on-demand` or an xorg.conf pinning X to `BusID "PCI:0:2:0"` would honour the wish
but put rendering back on the bad chip; and running the desktop on the 3080 costs
**205 MiB of 10240 (2%)** and a few percent idle, so the GPU is not meaningfully occupied.

Machine was left working: cable on the 3080's HDMI, `prime-select nvidia`,
`/etc/X11/xorg.conf.d/10-dummy.conf` removed (backup at `/etc/X11/10-dummy.conf.disabled`)
— that file was a headless config from 2026-02-28 forcing X onto a `dummy` driver, which is
why the physical monitor showed nothing while AnyDesk worked.

**Why:** the choice trades a working picture against a preference about GPU dedication, and
only Willy can make it. **How to apply:** give him the 2% number when he asks — the
objection to using the 3080 is bigger in principle than in practice. Full write-up for the
local Claude on btc is at `/srv/condivisa/SITUAZIONE.txt`. See
[[btc-boot-failure-and-v11-12-backup]] and [[btc-ssh-access]].
