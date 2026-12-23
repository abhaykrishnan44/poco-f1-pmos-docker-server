# POCO F1 Alpine dual boot

A touch boot selector and Alpine Linux/Docker dashboard for the POCO F1 (beryllium). The selector defaults to Alpine after five seconds and can restore the captured Android boot image. Alpine lives in an ext4 image on the SD card, leaving Android's internal data partition unchanged.

**Device-specific prototype.** The scripts deliberately require one exact Android boot image and kernel profile. They write the boot partition and can make the phone unbootable. Read [HANDOVER.md](HANDOVER.md) before building or installing. Do not use on another device or ROM without reviewing every guard and validating recovery.

## What is included

- `dashboard/src/` — touchscreen dashboard and local web interface
- `selector/` — early boot menu, USB networking and recovery initramfs
- `rootfs/` — Alpine startup, USB-only SSH and Android return helper
- `kernel/` — tested kernel image, configuration, preparation scripts and toolchain definitions
- `scripts/` — build, SD staging and guarded Android installation
- `AGENTS.md` and `HANDOVER.md` — operating guidance and project state

The Android boot backup, full phone backups, private keys, Wi-Fi credentials and conversation transcript are intentionally absent. The selector embeds the operator's local boot backup during the build.

## Build

Requirements include Docker with ARM64 emulation or native ARM64 support, Python 3, Git, OpenSSH, and ample free storage. The root filesystem is 8 GiB uncompressed. Docker may need considerably more space for its build cache and export. Commands below run from the repository root.

1. Obtain the **exact** 64 MiB Android boot backup for the tested phone. Its SHA-256 must be `2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7`. Keep an independent recovery copy off the phone.
2. Build the selector with `bash scripts/build-selector.sh /path/to/android-boot.img`.
3. Build the root filesystem with `bash scripts/build-rootfs.sh ~/.ssh/id_ed25519.pub`. Supply a public key only. The result is `local/rootfs.ext4`.
4. Stage onto a new directory on an existing compatible SD card with `bash scripts/stage-sd.sh /path/to/android-boot.img /Volumes/CARD/poco-f1-alpine`. Replace the mount path with the actual card. This copies the root filesystem, backup and checksum markers.
5. Follow the guarded installation procedure in [HANDOVER.md](HANDOVER.md#installing-on-a-fresh-matching-device).

Build outputs and local keys are excluded from Git. Scripts refuse to overwrite several existing outputs. Archive them before rebuilding. The built selector contains the private Android boot image and must stay private.

## Use

At boot, tap Android within five seconds or use Volume Down. Otherwise Alpine starts. Keep the SD card inserted. The dashboard Power page also offers Reboot to Android. With USB connected, log in using the key supplied at build time with `ssh root@10.42.0.2`. Verify the host key through a trusted channel before accepting it. SSH is bound to the USB address and uses public-key authentication.

Docker was tested with a RAM-only container, overlay2 and the bridge gateway. Wi-Fi is unresolved. Do not assume internet access or wireless networking works.
