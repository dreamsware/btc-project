---
name: btc-boot-failure-and-v11-12-backup
description: "btc's 2026-08-29 kernel panic — cause, fix, and the autoremove trap left behind"
metadata: 
  node_type: memory
  type: project
  originSessionId: af4cb36a-564f-4a8a-9fb1-982f997fa66c
  modified: 2026-08-30T14:46:50.178Z
---

On **2026-08-29** btc (192.168.1.156, the RTX 3080 box that hosts the `Condivisa` share —
see [[three-claude-instances-map]]) stopped booting with
`KERNEL PANIC — VFS: UNABLE TO MOUNT ROOT FS ON UNKNOWN BLOCK`. Fixed 2026-08-30.

**Root cause, confirmed.** `unattended-upgrades` auto-installed HWE kernel
**7.0.0-30-generic** on 2026-08-29 ~13:00. Kernel postinst runs `/etc/kernel/postinst.d/`
alphabetically: `dkms` before `initramfs-tools`. nvidia 590.48.01 and rtl8192eu do not
build against kernel 7.0, `dkms` exited 1, `run-parts` stopped — so
**`initrd.img-7.0.0-30-generic` was never generated**, while the symlinks and `grub.cfg`
had already been pointed at it. With `GRUB_DEFAULT=0`, `GRUB_TIMEOUT=0` and
`GRUB_TIMEOUT_STYLE=hidden`, every boot went straight to a kernel with no initramfs.

The panic was **deterministic, not intermittent** — the apparent randomness was only
whether the hidden menu got intercepted in time. `nomodeset 3` was a red herring: it
worked because it landed on a 6.17 entry, never because of the flag.

**The disk was never the problem** — single 64 GB SATA SSD (`ONDA S-12`, `/dev/sda`),
`hdparm -t` 231 MB/s, no NVMe in the machine at all.

**Fix applied:** `GRUB_TIMEOUT=8` + `GRUB_TIMEOUT_STYLE=menu` as a permanent safety net;
`update-initramfs -c -k 7.0.0-30-generic` to clear the immediate danger; then removed all
nine 7.0.0-30 and `*-hwe-24.04` packages. Symlinks and GRUB now point at **6.17.0-23**,
where nvidia 590.48.01 is built. `/etc/apt/apt.conf.d/52-no-kernel-autoupgrade`
blacklists `linux-image`, `linux-headers`, `linux-modules`, `linux-generic`, `linux-hwe`,
`nvidia-`, `libnvidia-` so this cannot recur; ordinary security updates still run.

**NEVER run `apt autoremove` on btc.** With the HWE metas gone, apt lists the **entire
CUDA 12.6 toolkit**, nsight, and `linux-image-6.17.0-23-generic` as "no longer required".
123 packages were `apt-mark manual`'d as protection, but verify with
`apt-get autoremove -s` before ever running it for real.

**Backup:** `C:\Users\fabio\Desktop\JEFF\FABIO\BACKUP-btc-20260830\` on alpha — 106 files,
13.3 MB, `include/version.h` reads **11.12**. Before this, v11.11 and v11.12 existed only
on btc; alpha's working copy was stale at v11.9. See [[lightspeed-version-branches]].

**Why:** the box is a single point of failure for in-flight work and its updates cannot be
trusted to leave it bootable. **How to apply:** re-copy to alpha after any work session
there; when apt misbehaves read the **head** of its output, not `tail` — a dpkg lock error
prints first and four repair attempts were wasted on truncated logs. Access via
[[btc-ssh-access]]. Temporary `NOPASSWD` sudo lives in `/etc/sudoers.d/99-claude` and
should be removed when remote work is done.
