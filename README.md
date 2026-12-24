# POCO F1 postmarketOS dual boot (Docker + touch dashboard)

Native SD-card **postmarketOS / Nura `v26.12` (`7.1.0-rc1-sdm845`, systemd, cgroup v2)** dual boot with **Android 12** on the POCO F1 (`beryllium`, Tianma panel / `nt36672a-ts`), featuring:

- **Native `7.1` 2-option DRM boot menu** (`postmarketOS` default after 5 s with **zero flash writes** to `boot`; tap `Android` or press `Volume Down` to restore the verified Android boot image and reboot).
- **Full dedicated SD card** (`GPT`: `512 MiB` `ext2` `/boot` + `~28.6 GiB` `ext4` `/`, no exFAT/loop overhead) → **`15.65 s` cold boot** (`4.59 s` kernel + `11.06 s` userspace).
- **Modern Docker stack:** `docker 29.10.2`, `containerd`, `overlayfs`, **`cgroup v2`**, `systemd` driver, `nftables`, **zero warnings**, native `ath10k` Wi-Fi.
- **Touch & web dashboard (`poco_display`):** Wi-Fi toggle/scan, stats/thermals, Docker/container manager, software **double-tap to wake** (mainline `novatek-nvt-ts`), **Reboot to Android**, **Reboot**, **Reboot to Fastboot**, and **Power Off**.
- **Cool & quiet idle:** `plymouth` splash & Linux penguin logo removed, `qcom,fastrpc` probe spam blacklisted, **`98%` idle CPU**, **`~361 MiB` RAM used / `4.86 GiB` available**.

> **Device-specific prototype.** Flashing `boot` or partitioning storage can make the phone unbootable. Always keep an independent off-device backup of your Android `boot` image (`64 MiB`) and personal SD card data. Read [HANDOVER.md](HANDOVER.md) and [AGENTS.md](AGENTS.md) before proceeding.

## Repository layout

- `dashboard/src/poco_display.c` — DRM touchscreen + web dashboard (`:80` / `:8080`), soft DT2W, portable backlight/`qcom-battery` support, Fastboot & Power Off controls
- `selector/menu_pmos.c` — native `7.1` 2-option DRM boot menu (`postmarketOS` default / `Android`)
- `selector/pmos-dualboot-hook.sh` — initramfs hook (`hooks-cleanup/10-poco-dualboot.sh`) that runs `poco-boot-menu` and safely restores Android when selected
- `Dockerfile` — ARM64 build for `poco_display` (`--target dashboard`) and legacy Alpine image
- `selector/menu.c`, `selector/init`, `rootfs/`, `kernel/`, `scripts/` — legacy Alpine Linux `4.9.337` (NGK) dual-boot sources preserved for reference
- `HANDOVER.md` & `AGENTS.md` — current verified state, hashes, rollback, and operating rules

Raw boot backups, private SSH keys, Wi-Fi credentials, vendor binaries, and transcripts are intentionally excluded from Git.

---

## Step-by-step tutorial (postmarketOS on native SD card)

### Prerequisites
- Unlocked bootloader POCO F1 (`beryllium`, Tianma display) with rooted Android 12 + Magisk and a verified `64 MiB` Android `boot` backup (`android_boot.img`, SHA-256 recorded).
- Dedicated microSD card (tested with `32 GB`), **backed up** before partitioning.
- Host machine with `fastboot`, `ssh`, `python3`, `zstd`, `cpio`, and Docker (ARM64 or emulation).

### 1. Download postmarketOS / Nura `v26.12`
Download the `xiaomi-beryllium` (`sxmo-de-sway` `v26.12`) `boot.img.xz` and `.img.xz` from the Nura/postmarketOS release mirror, verify their `.sha256` files, and extract into `local/pmos/` (ignored by Git).

### 2. Partition & format the SD card (native `ext2`/`ext4`)
Use `pmos-rescue-boot.img` (`pmos.debug-shell` over USB telnet `172.16.42.1:23`) or a card reader:
```sh
parted -s /dev/mmcblk0 mklabel gpt
parted -s -a optimal /dev/mmcblk0 mkpart pmOS_boot ext2 1MiB 513MiB
parted -s -a optimal /dev/mmcblk0 mkpart pmOS_root ext4 513MiB 100%
mkfs.ext2 -F -L pmOS_boot -U 952d6053-a3a7-4a52-85a7-98c5c25734e5 /dev/mmcblk0p1
mkfs.ext4 -F -L pmOS_root -U 806f3de1-29b4-4b67-93e1-460d5f262db7 /dev/mmcblk0p2
```
Keeping those UUIDs lets postmarketOS mount `/boot` and `/` directly with **no `exfat.ko` and no loop image overhead**.

Extract the official `pmos_boot` and `pmos_root` contents into those two partitions, install your SSH public key into `/root/.ssh/authorized_keys`, enable `sshd`, and verify `e2fsck -fn`.

### 3. Debloat, Docker, `nftables`, and silence `fastrpc`
After booting into postmarketOS over USB (`ssh root@172.16.42.1`):
1. Pin essentials in `/etc/apk/world` (`iproute2`, `libdrm`, `networkmanager`, `networkmanager-cli`, `networkmanager-wifi`, `networkmanager-systemd`, `openssh-nftrules`, `postmarketos-config-nftables-networkmanager`, `wpa_supplicant`, `wpa_supplicant-systemd`, `rmtfs`, `tqftpserv`) before removing unused Sxmo/desktop packages.
2. Disable/mask unused units (`tinydm`, `bluetooth`, `ModemManager`, `q6voiced`, `81voltd`, `hexagonrpcd-sdsp`, `iio-sensor-proxy`, `avahi-daemon`, `hkdm`, `routewrangler`, `rtkit-daemon`, `upower`, `msm-modem-uim-selection`, `polkit`, `bootmac@bluetooth`, `getty@tty1`, `serial-getty@ttyMSM0`, `modem-gnss`, `NetworkManager-wait-online`, `systemd-coredumpd`).
3. Set `deviceinfo_flash_kernel_on_update="false"` in `/usr/share/deviceinfo/deviceinfo` so `apk` triggers don't overwrite your boot menu image.
4. Install Docker + `nftables` and enable both:
   ```sh
   apk add docker docker-systemd nftables nftables-systemd iw curl jq
   systemctl enable docker nftables
   ```
   `/etc/nftables.d/51_docker.nft` allows `docker*`/`br-*` forwarding so bridge containers reach the internet cleanly.
5. Blacklist the failing `qcom,fastrpc` probe loop:
   ```sh
   printf 'blacklist fastrpc\ninstall fastrpc /bin/true\n' > /etc/modprobe.d/blacklist-fastrpc.conf
   ```
6. Copy your verified `android_boot.img` to `/var/lib/poco/android_boot.img` and install `/usr/sbin/poco-reboot-android` (checks size + SHA-256, writes `boot` with `conv=fsync`, verifies read-back, reboots).

### 4. Build & deploy `poco_display`
From the repo root:
```sh
docker build --target dashboard -o type=local,dest=local/db_out -f Dockerfile .
ssh root@172.16.42.1 'cat > /usr/bin/poco_display && chmod 755 /usr/bin/poco_display' < local/db_out/poco_display
```
Create and enable `/etc/systemd/system/poco-display.service` running `/usr/bin/poco_display` (with `After=plymouth-quit.service`).

### 5. Build & flash the native `7.1` 2-option boot menu
1. Strip `plymouth*` from your unpacked postmarketOS initramfs and add `vt.global_cursor_default=0 loglevel=3 quiet logo.nologo` to the boot image cmdline (removes both the spinner splash and the Linux penguin logo).
2. Compile `selector/menu_pmos.c` inside `alpine:3.20` (linking `-ldrm`) and copy it to `rd_native/usr/bin/poco-boot-menu`.
3. Copy `selector/pmos-dualboot-hook.sh` to `rd_native/hooks-cleanup/10-poco-dualboot.sh` (`chmod 755`).
4. Repack with `cpio -o -H newc | zstd -19`, pack into an Android boot image with `pmos_kernel` and updated SHA-1 header digest, then flash with read-back verification (`fastboot flash boot ...`).

---

## Daily use & recovery

- **At boot:** the **POCO Boot Manager** waits 5 seconds.
  - **Timeout / `postmarketOS` / `Volume Up`:** boots straight into postmarketOS (**zero flash writes**).
  - **`Android` / `Volume Down`:** verifies & flashes `/var/lib/poco/android_boot.img` and reboots into Android.
- **Dashboard Power page:** **Reboot to Android**, **Reboot**, **Reboot to Fastboot**, and **Power Off**.
- **Screen wake:** double-tap anywhere (software DT2W via backlight control) or press **Power**.
- **SSH:** `ssh root@172.16.42.1` (USB) or via Wi-Fi IP. Web dashboard listens on `:80` and `:8080`.
- **Return from Android / emergency recovery:** hold **Power + Volume Down** for Fastboot, then `fastboot flash boot <verified-image>.img`.

## Legacy Alpine `4.9` branch
The original Alpine Linux (`4.9.337-poco-docker #3`) sources remain in `kernel/`, `rootfs/`, and `scripts/` (last Alpine commit: `6a97d23`). postmarketOS on native `ext2`/`ext4` is now the default on `main` for modern container support (`cgroup v2`), native `ath10k` Wi-Fi, and easier long-term maintenance.
