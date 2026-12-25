# POCO F1 postmarketOS dual boot (Docker + touch dashboard)

Run a debloated **postmarketOS / Nura `v26.12` (`7.1.0-rc1-sdm845`, systemd, cgroup v2)** Linux server on your **POCO F1 (`beryllium`, Tianma panel / `nt36672a-ts`)** for Docker, Home Assistant, Kavita/manga/anime readers, and Portainer.

Choose whichever setup fits your phone:

| Mode | Where Linux lives | Keeps Android? | Needs microSD? | Boot time |
|---|---|---|---|---|
| **Option 1: Single Boot** | Internal storage (`userdata`) | No (replaces Android data) | No | ~`15 s` |
| **Option 2: Dual Boot** | Dedicated microSD card (`ext2` + `ext4`) | Yes (5 s boot menu, default Linux) | Yes (`16–32 GB+`) | ~`15–25 s` |

### Highlights
- **Pre-debloated Nura `v26.12` image:** 560+ unused desktop/phone packages removed, `plymouth` splash & Linux penguin logo stripped, `qcom,fastrpc` blacklisted, `slpi` watchdog stopped → **`98%` idle CPU**, **`~360 MiB` RAM used / `4.8 GiB` available**.
- **Modern Docker stack:** `docker 29.x`, `overlayfs`, **`cgroup v2`**, `systemd`, `nftables` (ports `80`/`8080` open over Wi-Fi), native `ath10k` Wi-Fi with deterministic MAC.
- **Built-in touch & web dashboard (`poco_display`):** Wi-Fi scan/toggle (auto-connects last 2 SSIDs via NetworkManager), stats/thermals, Docker manager, software **double-tap to wake**, **`50–66%` bypass charge limit**, **Reboot to Android**, **Reboot**, **Reboot to Fastboot**, and **Power Off**.

> **Safety warning:** Unlocking the bootloader and flashing partitions can erase data or make a device unbootable if done on the wrong model. Confirm your device is a **POCO F1 (`beryllium`)** with an unlocked bootloader, and **back up any important data** before starting.

---

## Easiest Method: One-ZIP Interactive TWRP Installer (Recommended for Beginners)

Download **`poco-f1-pmos-installer-twrp.zip`** from [GitHub Releases (`v2.2-pmos`)](https://github.com/abhaykrishnan44/poco-f1-postmarketos-dualboot/releases/latest) — **no computer commands needed**:

1. Copy **`poco-f1-pmos-installer-twrp.zip`** to your POCO F1 (or microSD card).
2. Boot into **TWRP** (**Power + Volume Up**), tap **Install**, select `poco-f1-pmos-installer-twrp.zip`, and swipe to flash.
3. Choose your install mode with the **Volume buttons** when prompted:
   - **Volume UP** → **Dual Boot (microSD card, keeps Android intact)** — automatically backs up your Android `boot.img`, partitions & formats the microSD card, installs postmarketOS, and flashes the 5-second boot menu.
   - **Volume DOWN** → **Single Boot (internal storage, WIPES Android data)** — formats `cache` (`/boot`) & `userdata` (`/`), installs postmarketOS, and flashes the logo-free single-boot image.
   *(Both modes ask you to press **Volume UP** to confirm before erasing anything — press **Volume DOWN** to cancel safely.)*
4. Reboot. Connect Wi-Fi on the touchscreen **Wi-Fi** tab and open the web dashboard at `http://<phone-ip>/`:
   - **Default login:** username **`admin`**, password **`12345`** *(change it under **Stats → Account** after your first login!)*

---

## Downloads (from [GitHub Releases](https://github.com/abhaykrishnan44/poco-f1-postmarketos-dualboot/releases/latest))

All release assets are **secret-free** (no SSH keys, no Wi-Fi passwords, no Android boot backups, no personal data):

- `poco-f1-pmos-installer-twrp.zip` — **all-in-one interactive TWRP installer** (Dual Boot + Single Boot, volume-button chooser, debloated Nura `v26.12` + `poco_display` included)
- `poco-f1-pmos-dashboard-arm64` — standalone prebuilt `poco_display` binary (default login `admin` / `12345`)
- `SHA256SUMS.txt` — checksums for every file
- *(Manual individual assets are available on the [`v2.1-pmos` release](https://github.com/abhaykrishnan44/poco-f1-postmarketos-dualboot/releases/tag/v2.1-pmos): `poco-f1-nura-v26.12-debloated.zip`, `poco-f1-pmos-boot-single-logo-free.img`, `poco-f1-pmos-boot-single-twrp.zip`, `poco-f1-pmos-boot-menu-arm64`, `poco-f1-pmos-setup.sh`)*

---

## Option 1: Single Boot (No Android, No SD Card)

Best if you want a dedicated, always-on POCO F1 home server using internal storage.

### What you need
- **POCO F1 (`beryllium`)** with an **unlocked bootloader**
- **Computer** (Windows / macOS / Linux) with **Android Platform Tools (`fastboot`)** and **SSH**
- **USB data cable** (charge-only cables will not work)
- Downloaded files from Releases:
  - `poco-f1-pmos-boot-single-logo-free.img` (or `poco-f1-pmos-boot-single-twrp.zip` for TWRP)
  - `poco-f1-nura-v26.12-debloated.zip` *(or the official Nura `v26.12` `.img.xz` rootfs image)*

> **Backup note:** Flashing `userdata` erases all Android user data on internal storage. Back up photos/files first.

### Step-by-step install (Fastboot)
1. **Verify Fastboot sees your phone:**
   Hold **Power + Volume Down** until **FASTBOOT** appears, plug into USB, and run:
   ```sh
   fastboot devices
   ```
2. **Download the official Nura `v26.12` rootfs image** (for a quick raw `fastboot flash userdata`):
   - From `https://images.nura.eco/bpo/v26.12/xiaomi-beryllium/sxmo-de-sway/20261214-0043/`
   - Extract `20261214-0043-nura-v26.12-sxmo-de-sway-xiaomi-beryllium-tianma.img.xz` to get the `.img` file.
3. **Flash the boot image and rootfs:**
   ```sh
   fastboot flash boot poco-f1-pmos-boot-single-logo-free.img
   fastboot flash userdata 20261214-0043-nura-v26.12-sxmo-de-sway-xiaomi-beryllium-tianma.img
   fastboot reboot
   ```
   *(If you prefer **TWRP** for the boot image: copy `poco-f1-pmos-boot-single-twrp.zip` to the phone, tap **Install**, and swipe to flash. Still flash `userdata` via Fastboot once.)*
4. **Wait ~20 seconds and connect via USB SSH:**
   ```sh
   ssh user@172.16.42.1
   ```
5. **Install the dashboard and apply all server tweaks in one command:**
   Copy `poco-f1-pmos-dashboard-arm64` and `poco-f1-pmos-setup.sh` to the phone (using `scp`), then run:
   ```sh
   sudo mv poco-f1-pmos-dashboard-arm64 /usr/bin/poco_display
   sudo chmod 755 /usr/bin/poco_display
   sudo sh poco-f1-pmos-setup.sh --debloat
   sudo reboot
   ```
   *(Add `--install-portainer-agent` if you want Portainer Agent running on port `9001`.)*

### After first boot (Option 1)
- Connect Wi-Fi on the touchscreen **Wi-Fi** tab (or run `nmcli dev wifi connect "YOUR_WIFI" password "YOUR_PASS"`).
- Open the web dashboard at `http://<phone-ip>/` (or `:8080`). Default login: **`admin` / `12345`** (change it under **Stats → Account** after first login).
- To go back to Android later, flash an official Android ROM/boot image via Fastboot.

---

## Option 2: Dual Boot with Android (Dedicated microSD Card)

Best if you want to keep Android intact on internal storage and boot postmarketOS natively off a microSD card, with a **5-second touch/volume boot menu** that defaults to postmarketOS with **zero flash writes** to `boot` on normal boots.

### What you need
- **POCO F1 (`beryllium`)** with an **unlocked bootloader** and **rooted Android** (Magisk recommended)
- **Verified backup of your Android `64 MiB` `boot` partition** (`android_boot.img`) — keep one copy on your computer!
- **Dedicated microSD card** (`16 GB` minimum, `32 GB+` recommended) — **all existing files on the card will be erased**
- **Computer** with `fastboot`, `ssh`, `python3`, `cpio`, `zstd`, and a **microSD card reader** (or Linux tools to partition/extract)
- **USB data cable**
- Downloaded files from Releases:
  - `poco-f1-nura-v26.12-debloated.zip`
  - `poco-f1-pmos-boot-menu-arm64`
  - Official Nura `v26.12` `boot.img` (from the link in Option 1, used as input to pack the dual-boot menu image)

### Step-by-step install
1. **Back up everything on your microSD card** to your computer, and confirm you have a working `android_boot.img` (`64 MiB`) saved off-device.
2. **Partition and format the microSD card** (replace `/dev/sdX` with your card reader device — double-check with `lsblk` first!):
   ```sh
   sudo parted -s /dev/sdX mklabel gpt
   sudo parted -s -a optimal /dev/sdX mkpart pmOS_boot ext2 1MiB 513MiB
   sudo parted -s -a optimal /dev/sdX mkpart pmOS_root ext4 513MiB 100%
   sudo mkfs.ext2 -F -L pmOS_boot -U 952d6053-a3a7-4a52-85a7-98c5c25734e5 /dev/sdX1
   sudo mkfs.ext4 -F -L pmOS_root -U 806f3de1-29b4-4b67-93e1-460d5f262db7 /dev/sdX2
   ```
   Using those exact UUIDs lets postmarketOS mount `/boot` and `/` directly with **no exFAT or loop-image overhead**.
3. **Extract the pre-debloated Nura `v26.12` image onto the card:**
   ```sh
   unzip poco-f1-nura-v26.12-debloated.zip
   sudo mkdir -p /mnt/pmos_boot /mnt/pmos_root
   sudo mount /dev/sdX1 /mnt/pmos_boot
   sudo mount /dev/sdX2 /mnt/pmos_root
   sudo zstd -dc nura-v26.12-debloated-boot.tar.zst | sudo tar --numeric-owner -C /mnt/pmos_boot -xf -
   sudo zstd -dc nura-v26.12-debloated-rootfs.tar.zst | sudo tar --numeric-owner -C /mnt/pmos_root -xf -
   ```
4. **Add your SSH public key and your Android boot backup** before unmounting:
   ```sh
   sudo mkdir -p /mnt/pmos_root/root/.ssh
   sudo cp ~/.ssh/id_ed25519.pub /mnt/pmos_root/root/.ssh/authorized_keys
   sudo chmod 700 /mnt/pmos_root/root/.ssh
   sudo chmod 600 /mnt/pmos_root/root/.ssh/authorized_keys

   sudo mkdir -p /mnt/pmos_root/var/lib/poco
   sudo cp /path/to/your/android_boot.img /mnt/pmos_root/var/lib/poco/android_boot.img
   sudo sync
   sudo umount /mnt/pmos_boot /mnt/pmos_root
   ```
   *(Both the boot menu and `/usr/bin/poco-reboot-android` automatically read `/var/lib/poco/android_boot.sha256` when present — store your `android_boot.img` SHA-256 there with `sha256sum android_boot.img > /mnt/pmos_root/var/lib/poco/android_boot.sha256`!)*
5. **Build the dual-boot menu `boot.img`** (clone this repo first):
   ```sh
   bash scripts/build-pmos-boot-img.sh \
     --boot /path/to/official-boot.img \
     --mode dualboot \
     --menu-bin /path/to/poco-f1-pmos-boot-menu-arm64 \
     --output local/pmos-dualboot.img
   ```
   *(Optional: wrap into a TWRP-flashable ZIP with `bash scripts/build-twrp-zip.sh local/pmos-dualboot.img local/poco-f1-pmos-dualboot-twrp.zip`.)*
6. **Insert the microSD card, enter Fastboot (`Power + Volume Down`), and flash:**
   ```sh
   fastboot flash boot local/pmos-dualboot.img
   fastboot reboot
   ```

### After first boot (Option 2)
- At boot, the **POCO Boot Manager** waits 5 seconds:
  - **Timeout / `postmarketOS` / `Volume Up`:** boots straight into postmarketOS (**zero flash writes**).
  - **`Android` / `Volume Down`:** verifies and flashes `/var/lib/poco/android_boot.img`, then reboots into Android.
- Connect via USB SSH (`ssh root@172.16.42.1`).
- Connect Wi-Fi on the touchscreen **Wi-Fi** tab (auto-connects last 2 SSIDs via NetworkManager).
- Open the web dashboard at `http://<phone-ip>/` or `:8080` (default login: **`admin` / `12345`**; change it under **Stats → Account**).
- Optional: run `docker run -d -p 9001:9001 --name portainer_agent --restart=always -v /var/run/docker.sock:/var/run/docker.sock -v /var/lib/docker/volumes:/var/lib/docker/volumes -v /:/host portainer/agent:latest` to manage it from Portainer.
- **Returning from Android:** hold **Power + Volume Down** for Fastboot and flash `local/pmos-dualboot.img` (or update your Magisk re-arm script to re-arm `pmos-dualboot.img`).

---

## Daily controls & troubleshooting

- **Screen wake:** double-tap anywhere (software DT2W) or press **Power**.
- **Power page:** **Reboot to Android**, **Reboot**, **Reboot to Fastboot**, **Power Off**.
- **Battery protection:** automatically caps `pmi8998-charger/current_max` to `100 mA` at `>= 66%` and resumes `1500 mA` at `<= 50%` (USB stays online).
- **Dashboard not loading over Wi-Fi?** Check `/etc/nftables.d/52_poco_dash.nft` exists and `systemctl status nftables`.
- **Emergency recovery:** hold **Power + Volume Down** for Fastboot and flash your verified `boot.img`.

---

## Building from source (advanced)

```sh
# Build touchscreen & web dashboard (requires Docker)
docker build --target dashboard -o type=local,dest=local/db_out -f Dockerfile .

# Build clean logo-free single-boot image
bash scripts/build-pmos-boot-img.sh --boot /path/to/official-boot.img --mode single --output local/pmos-singleboot.img

# Wrap any boot.img into a TWRP-flashable ZIP
bash scripts/build-twrp-zip.sh local/pmos-singleboot.img local/poco-f1-pmos-single-twrp.zip
```

## Repository layout
- `dashboard/src/poco_display.c` — DRM touchscreen + web dashboard, soft DT2W, `50–66%` bypass charge limit, NetworkManager Wi-Fi, Fastboot & Power Off
- `selector/menu_pmos.c` & `selector/pmos-dualboot-hook.sh` — native `7.1` 2-option DRM boot menu & initramfs hook
- `scripts/setup-pmos.sh` — one-shot post-install script (single or dual boot)
- `scripts/build-pmos-boot-img.sh` — builds logo-free `single` or `dualboot` `boot.img`
- `scripts/build-twrp-zip.sh` — wraps any `boot.img` into a verified TWRP-flashable ZIP
- `Dockerfile` — ARM64 build for `poco_display`
- `kernel/`, `rootfs/`, `selector/menu.c`, `selector/init` — legacy Alpine Linux `4.9.337` (NGK) sources kept for reference
- `HANDOVER.md` & `AGENTS.md` — verified hashes, live state, recovery, and safety rules
