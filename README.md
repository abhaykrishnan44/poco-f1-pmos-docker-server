# POCO F1 postmarketOS dual boot (Docker + touch dashboard)

Run **postmarketOS / Nura `v26.12` (`7.1.0-rc1-sdm845`, systemd, cgroup v2)** on your POCO F1 (`beryllium`, Tianma panel / `nt36672a-ts`) as a cool, quiet home server for **Docker, Home Assistant, Kavita/manga/anime readers, and Portainer** — either:

- **Single boot (internal storage — NO Android, NO SD card)** — easiest for a dedicated server.
- **Dual boot with Android 12 (dedicated microSD card)** — keeps Android data untouched with a 5-second touch/volume boot menu (`postmarketOS` default, **zero flash writes** on normal boots).

### Key features
- **Fast cold boot:** **`15.65 s`** native (`4.59 s` kernel + `11.06 s` userspace; ~`20–25 s` with 5 s dual-boot menu).
- **Modern Docker stack:** `docker 29.10.2`, `overlayfs`, **`cgroup v2`**, `systemd`, `nftables`, **zero warnings**, native `ath10k` Wi-Fi with deterministic MAC (`10-poco-stable-mac.conf`).
- **Touch & web dashboard (`poco_display`):** Wi-Fi scan/toggle (last 2 SSIDs auto-connect via NetworkManager), stats/thermals, Docker manager, software **double-tap to wake**, **`50–66%` bypass charge limit** (`pmi8998-charger/current_max`), **Reboot to Android**, **Reboot**, **Reboot to Fastboot**, and **Power Off**.
- **Cool & quiet idle:** `plymouth` splash & penguin logo stripped, `qcom,fastrpc` blacklisted, `slpi` watchdog stopped → **`98%` idle CPU**, **`~361 MiB` RAM used / `4.86 GiB` available**.

> **Warning:** Unlocking the bootloader and flashing partitions can erase data or brick a device if done on the wrong model. Only use on a POCO F1 (`beryllium`) with an unlocked bootloader. Always back up your data and keep a copy of your Android `boot.img` before modifying partitions.

---

## Beginner Quick-Start Guide

### What you need
1. **POCO F1 (`beryllium`)** with an **unlocked bootloader** (and **Fastboot** / `platform-tools` installed on your computer).
   - Check in Fastboot mode (hold **Power + Volume Down**):
     ```sh
     fastboot devices
     ```
2. **Download the latest release assets** from [GitHub Releases (`v2.1-pmos`)](https://github.com/abhaykrishnan44/poco-f1-postmarketos-dualboot/releases/latest):
   - `poco-f1-pmos-boot-single-logo-free.img` — clean, logo-free postmarketOS `7.1` boot image (**no SSH keys, no personal data**)
   - `poco-f1-pmos-boot-single-twrp.zip` — same image packed as a **TWRP-flashable ZIP** (with `beryllium` check + SHA-256 verification)
   - `poco-f1-pmos-dashboard-arm64` — prebuilt `poco_display` touch & web dashboard binary
   - `poco-f1-pmos-boot-menu-arm64` — prebuilt 2-option DRM boot menu binary (for dual boot)
   - `poco-f1-pmos-setup.sh` — one-shot setup script (Docker, `nftables`, stable MAC, `fastrpc`/`slpi` fix, `50–66%` charge limit, optional Portainer Agent)
3. **Download the official postmarketOS / Nura `v26.12` rootfs image** for `xiaomi-beryllium`:
   - `https://images.nura.eco/bpo/v26.12/xiaomi-beryllium/sxmo-de-sway/20261214-0043/`
   - Extract `20261214-0043-nura-v26.12-sxmo-de-sway-xiaomi-beryllium-tianma.img.xz` (gives you the `.img` file).

---

### Option A: Single Boot (NO Android, NO SD card — easiest!)

This installs postmarketOS onto your phone's **internal storage (`userdata`)**. Android's personal data will be erased, so **back up first**.

1. Put the phone in **Fastboot** mode (hold **Power + Volume Down**).
2. Flash the logo-free boot image **or** use TWRP:
   - **Via Fastboot (recommended):**
     ```sh
     fastboot flash boot poco-f1-pmos-boot-single-logo-free.img
     fastboot flash userdata 20261214-0043-nura-v26.12-sxmo-de-sway-xiaomi-beryllium-tianma.img
     fastboot reboot
     ```
   - **Via TWRP (for the boot image):**
     Copy `poco-f1-pmos-boot-single-twrp.zip` to the phone, tap **Install**, and swipe to flash. *(Still flash `userdata` via Fastboot as above on first install.)*
3. Plug the phone into your computer with USB, wait ~20 seconds, and connect via SSH:
   ```sh
   ssh user@172.16.42.1
   ```
   *(On the first official boot, you can also enable root SSH or use `sudo`.)*
4. Copy `poco-f1-pmos-dashboard-arm64` and `poco-f1-pmos-setup.sh` to the phone and run the one-shot setup:
   ```sh
   sudo mv poco-f1-pmos-dashboard-arm64 /usr/bin/poco_display
   sudo chmod 755 /usr/bin/poco_display
   sudo sh poco-f1-pmos-setup.sh --debloat --install-portainer-agent
   sudo reboot
   ```
   - Optional: omit `--install-portainer-agent` if you don't use Portainer.
   - After reboot, connect Wi-Fi on the phone screen (or via `nmcli dev wifi connect "YOUR_WIFI" password "YOUR_PASS"`).
   - Open the web dashboard at `http://<phone-ip>/` (initial password is in `/var/lib/poco/initial-web-password`).

> **Tip:** To return to Android later from single boot, flash your original Android ROM/boot image via Fastboot.

---

### Option B: Dual Boot with Android 12 (dedicated microSD card)

This keeps Android untouched on internal storage and runs postmarketOS natively off your **microSD card** (`GPT`: `512 MiB` `ext2` `/boot` + remaining space `ext4` `/`).

1. **Back up** everything on your microSD card and keep a verified copy of your rooted Android `64 MiB` `boot` image (`android_boot.img`).
2. **Partition & format the microSD card** (on a Linux/card reader or via `pmos-rescue-boot.img` telnet shell):
   ```sh
   parted -s /dev/mmcblk0 mklabel gpt
   parted -s -a optimal /dev/mmcblk0 mkpart pmOS_boot ext2 1MiB 513MiB
   parted -s -a optimal /dev/mmcblk0 mkpart pmOS_root ext4 513MiB 100%
   mkfs.ext2 -F -L pmOS_boot -U 952d6053-a3a7-4a52-85a7-98c5c25734e5 /dev/mmcblk0p1
   mkfs.ext4 -F -L pmOS_root -U 806f3de1-29b4-4b67-93e1-460d5f262db7 /dev/mmcblk0p2
   ```
   Using those exact UUIDs lets postmarketOS mount `/boot` and `/` directly with **zero loop/exFAT overhead**.
3. Copy the contents of the official `pmos_boot` and `pmos_root` partitions into `mmcblk0p1` and `mmcblk0p2`, install your SSH public key in `/root/.ssh/authorized_keys`, and enable `sshd`.
4. Build the **dual-boot menu** `boot.img` using the included script (never embeds your private Android backup — reads it from `/var/lib/poco/android_boot.img` at boot):
   ```sh
   bash scripts/build-pmos-boot-img.sh \
     --boot /path/to/official-boot.img \
     --mode dualboot \
     --menu-bin /path/to/poco-f1-pmos-boot-menu-arm64 \
     --output local/pmos-dualboot.img
   ```
   - Optional: wrap it into a TWRP-flashable ZIP with:
     ```sh
     bash scripts/build-twrp-zip.sh local/pmos-dualboot.img local/poco-f1-pmos-dualboot-twrp.zip
     ```
5. Flash via Fastboot (or TWRP):
   ```sh
   fastboot flash boot local/pmos-dualboot.img
   fastboot reboot
   ```
6. Run `setup-pmos.sh` as in **Option A step 4**, and copy your verified `android_boot.img` to `/var/lib/poco/android_boot.img` on the phone (so both the boot menu and the dashboard **Reboot to Android** button can restore Android).

---

## Daily use & controls

- **Boot menu (dual boot mode):** waits 5 seconds.
  - **Timeout / `postmarketOS` / `Volume Up`:** boots straight into postmarketOS (**zero flash writes**).
  - **`Android` / `Volume Down`:** verifies `/var/lib/poco/android_boot.img` and flashes it to `boot`, then reboots into Android.
- **Dashboard (`poco_display`):**
  - **Wi-Fi tab:** scan, connect, toggle Wi-Fi On/Off, auto-connect last 2 SSIDs (via NetworkManager).
  - **Stats tab:** battery voltage/current/temp, **`50–66%` bypass charge limit** status, CPU/RAM/storage/thermals.
  - **Docker / Containers tabs:** start/stop/restart containers, view images and LAN URLs.
  - **Power tab:** **Reboot to Android**, **Reboot**, **Reboot to Fastboot**, **Power Off**.
  - **Wake screen:** double-tap anywhere (software DT2W) or press **Power**.
- **Access:**
  - USB SSH: `ssh root@172.16.42.1`
  - Web dashboard: `http://<phone-ip>/` or `:8080` (default password in `/var/lib/poco/initial-web-password`)
  - Portainer Agent (if enabled): `https://<phone-ip>:9001`

---

## Building from source (advanced)

```sh
# 1. Build touchscreen & web dashboard (requires Docker)
docker build --target dashboard -o type=local,dest=local/db_out -f Dockerfile .

# 2. Build clean single-boot image (strips plymouth + penguin logo)
bash scripts/build-pmos-boot-img.sh \
  --boot /path/to/official-boot.img \
  --mode single \
  --output local/pmos-singleboot.img

# 3. Wrap any boot.img into a TWRP-flashable ZIP
bash scripts/build-twrp-zip.sh local/pmos-singleboot.img local/poco-f1-pmos-single-twrp.zip
```

## Repository layout
- `dashboard/src/poco_display.c` — DRM touchscreen + web dashboard, soft DT2W, `50–66%` bypass charge limit, NetworkManager Wi-Fi, Fastboot & Power Off
- `selector/menu_pmos.c` & `selector/pmos-dualboot-hook.sh` — native `7.1` 2-option DRM boot menu & hook
- `scripts/setup-pmos.sh` — one-shot post-install script (single or dual boot)
- `scripts/build-pmos-boot-img.sh` — builds logo-free `single` or `dualboot` `boot.img`
- `scripts/build-twrp-zip.sh` — wraps any `boot.img` into a verified TWRP-flashable ZIP
- `Dockerfile` — ARM64 build for `poco_display`
- `kernel/`, `rootfs/`, `selector/menu.c`, `selector/init` — legacy Alpine Linux `4.9.337` (NGK) sources kept for reference
- `HANDOVER.md` & `AGENTS.md` — verified hashes, live state, recovery, and safety rules
