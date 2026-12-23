# POCO F1 dual-boot handover

## Current state

The tested device is a rooted POCO F1, codename `beryllium`, with Android 12 and Magisk. The original boot backup is a 64 MiB image with SHA-256 `2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7`. This is a device-specific patched Android boot image. The installed selector at the last verified boot had SHA-256 `eab4d5829adf789122dcec0df61ea62ed7cff5746e15ceae7d1a0400de48999c`. A rebuilt selector will generally have a different hash.

The selector defaults to Alpine after five seconds and supports touch and volume keys. Android selection restores the embedded Android boot image and reboots. A Magisk late-start service re-arms the selector after Android boots. The Alpine root filesystem is an 8 GiB ext4 file on the SD card at `poco-f1-alpine/rootfs.ext4`. The existing internal Android partition table was preserved. The original SD volume was `6AA1-6241`, which is not a portable identifier.

Docker 26.1.5 and kernel `4.9.337-poco-docker` were verified. A RAM-only container ran with overlay2 and reached the Docker bridge gateway. USB NCM, the dashboard, Android return, Magisk re-arm, and USB SSH were tested. Docker internet access was not verified. CPU quota and block I/O throttling were reported unavailable. The dashboard safe inset was installed and compiled, with touch-coordinate mapping adjusted. Its appearance on the physical display still needs visual confirmation.

Wi-Fi remains broken in Alpine. Android showed a working `wlan0` and successful ICNSS QMI handshake. Alpine had no `wlan0` and zero ICNSS handshake counters. Vendor service experiments did not resolve it. A traced RAM-only experiment coincided with an unexpected reboot. The cause was not established and pstore was empty. Alpine, USB SSH and Docker recovered. Do not repeat modem or firmware experiments unattended.

## Architecture

The boot image uses the original header and appended device trees, the custom kernel, and a selector initramfs. `selector/init` checks the boot tag and kernel fingerprint before restoring the embedded Android image. It mounts the SD card and the ext4 image and switches root into Alpine. The USB gadget uses NCM at `10.42.0.2` and a limited DHCP server. The relay exposes the dashboard web service over USB IPv6. The touchscreen dashboard uses DRM and Linux input events.

`rootfs/etc/poco/boot` mounts runtime filesystems and cgroups, places transient logs in RAM, mounts vendor, persist and modem partitions read-only, configures USB and generates SSH host keys. `rootfs/etc/inittab` starts the dashboard, Docker and SSH. The SD root filesystem and Docker data remain writable. Keep writes low and monitor SD health. Do not remove the card while Alpine is running.

The dashboard creates a web password under `/var/lib/poco/initial-web-password` on first use. Treat it as a secret. The HTTP interface has no TLS. Use a trusted USB connection. SSH listens on the USB address, permits root public-key login, and disables password authentication and forwarding. The installed phone has both a restricted automation key and the owner's interactive key. Fresh builds install only the public key supplied to the build script.

## Installing on a fresh matching device

This procedure is for a **fresh, matching** installation with the original boot image currently installed. The installer refuses existing dual-boot state. It has not been tested end-to-end on a fresh device since these scripts were assembled.

1. Verify the exact device, boot checksum, bootloader/recovery access, Magisk root, SD layout and an independently restorable Android backup. Verify fastboot can see the phone. Do not proceed on a checksum mismatch. No repartitioning is required.
2. Build the selector and root filesystem as in the README. Stage the SD card. The selector expects the card's second partition at `/dev/mmcblk0p2` and the specified file path. Review the actual block layout before installing.
3. Run `bash scripts/prepare-android-stage.sh /path/to/android-boot.img`. Copy `local/android-stage` with ADB to `/data/local/tmp/poco-f1-install`. Verify the card is mounted in Android and identify its real path under `/mnt/media_rw`.
4. In an interactive rooted Android shell run `sh /data/local/tmp/poco-f1-install/install-android.sh /mnt/media_rw/VOLUME/poco-f1-alpine`. Review the prompt and type INSTALL only after checking recovery. This writes the boot partition and installs a Magisk re-arm service. It verifies the write and attempts to restore Android on failure.
5. Reboot manually. The menu defaults to Alpine. Check USB SSH, touch, Docker and Android return. Verify that Android boots and the service re-arms the selector before relying on dual boot.

The installer does not partition, format, reboot or repair a mismatched phone. It checks image and marker hashes but does not validate the entire SD filesystem. The operator must verify the SD image and backup independently. Never use the tested boot image or recovery guards on a different ROM.

## Recovery and existing installations

The Android return helper checks the current boot hash against the SD marker and verifies the Android backup before writing. The selector's Android path also validates its boot tag and kernel fingerprint. A failed write can leave the device unable to boot. Keep a verified copy of the original boot image on the host and a working fastboot recovery route.

For permanent Android-only operation, boot rooted Android, disable or remove `/data/adb/service.d/poco-selector-rearm.sh`, then restore the verified original boot image with fastboot. Disabling the service alone does not replace the selector. Confirm the target device and original checksum before flashing. The service and images live under `/data/adb/poco-dualboot`. Do not delete backups until recovery is verified.

On the existing phone, use USB SSH for routine inspection. The local workspace helper `work/poco_ssh/poco-ssh` uses a dedicated restricted key and pinned host key. Its private key is local only. The owner can use their own key with `ssh root@10.42.0.2`. Verify the host key independently on first connection. The local helper is intentionally outside the repository.

## Rebuilding the kernel

The included `kernel/Image.gz` is the tested compressed kernel, without appended device trees. SHA-256 is `10f5d3d5f6480672364e1db350bd67e916296fa9df3b67d973b4e4735660848b`. The selector packer appends device trees from the matching local Android image.

The source base is [NGK](https://github.com/Pierre2324/NGK_android_kernel_xiaomi_sdm845) commit `294d27e2ffbd55dc78db0a5b4ad59eea9373c706`. Kernel source is GPL-2.0; see `kernel/COPYING`. The preparation script and config document the local changes. The build uses case-sensitive Docker volumes because the kernel contains filenames that differ only by case. Run `bash scripts/build-kernel.sh` on a host with Docker amd64 support. It clones the pinned source into the `poco-f1-kernel-src` Docker volume, applies preparation edits, and builds in the `poco-f1-kernel-out` volume. The source build recipe has not been independently rebuilt from scratch in this handover. Toolchain and timestamps can change output bytes.

The selector build intentionally accepts only the included kernel fingerprint. A rebuilt kernel requires separate testing, a reviewed update to the packer and selector recovery fingerprint, and an updated installation profile. Do not substitute it blindly.

## Next work

Investigate Wi-Fi offline first. Compare Android's ICNSS/QMI, vendor service startup, remote processor state and firmware paths with Alpine. Vendor service tests used RAM-backed calibration copies, private mount/PID namespaces and read-only vendor/persist mounts. They still exercise real hardware and can reboot the phone. Do not persist SELinux bypass shims or write modem calibration partitions. Gather bounded logs and establish a recovery plan before another test.

Verify the dashboard notch spacing and touch alignment visually. Improve reproducible kernel builds and test the fresh-install workflow on a recoverable matching device. Consider pinning package versions and container digests for stronger reproducibility. Never publish raw boot backups, full partition dumps, private keys, Wi-Fi passwords or private transcripts.
