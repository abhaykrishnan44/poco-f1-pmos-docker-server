# Agent guidance

Read README.md and HANDOVER.md before changing build, boot, or recovery code.

- Treat the phone as a live device. Inspect state over SSH (`root@172.16.42.1`) first and record checksums before any write.
- Keep Android internal data and partition tables intact. Do not flash, repartition, format, or reboot without explicit user authorization for the specific operation.
- Use verified SHA-256 checks before and after writing `/dev/disk/by-partlabel/boot`. Always preserve an off-device recovery copy of the original `64 MiB` Android boot image (`2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7`).
- Keep raw backups, private SSH keys, credentials, Wi-Fi settings, vendor binaries, and transcripts outside Git. Never commit files from `local/` or a phone dump.
- On the active native **postmarketOS (`7.1.0-rc1-sdm845`)** setup:
  - Preserve `deviceinfo_flash_kernel_on_update="false"` in `/usr/share/deviceinfo/deviceinfo` so `apk` triggers do not overwrite `pmos-native-menu-boot.img`.
  - Keep `vt.global_cursor_default=0 loglevel=3 quiet logo.nologo`, `/etc/modprobe.d/blacklist-fastrpc.conf`, `nftables` (`51_docker.nft`), and `uses_soft_dt2w()` / `is_alpine_usb_subnet()` guards in `dashboard/src/poco_display.c`.
  - Never modify `/dev/mmcblk0` partitions without verified off-device backups.
- On legacy **Alpine (`4.9.337`)** sources:
  - The prebuilt selector guard (`3bcd32ac...`) must match `kernel/Image.gz` (`410ba18f...`). Do not assume a rebuilt kernel matches the tested binary.
- Test shell syntax, Python packing guards, and C compilation before committing. Update `HANDOVER.md` with verified results, hashes, limits, and rollback instructions.
