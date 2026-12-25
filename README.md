# POCO F1 postmarketOS Docker Server (`poco-f1-pmos-docker-server`)

Turn a **POCO F1 (`beryllium`, Tianma panel / `nt36672a-ts`)** into a low-power, always-on **Docker container server** running a debloated **postmarketOS / Nura `v26.12` (`7.1.0-rc1-sdm845`, `systemd`, `cgroup v2`)** build — with optional **Dual Boot (Android kept intact on internal storage)** and optional **preloaded offline Portainer CE**.

Choose whichever setup fits your phone:

| Mode | Where Linux lives | Keeps Android? | Needs microSD? | Boot time |
|---|---|---|---|---|
| **Option 1: Single Boot** | Internal storage (`userdata`) | No (replaces Android data) | No | ~`15 s` |
| **Option 2: Dual Boot** | Dedicated microSD card (`ext2` + `ext4`) | Yes (5 s boot menu, default Linux) | Yes (`16–32 GB+`) | ~`15–25 s` |

### Highlights
- **Container-first, debloated Nura `v26.12` image:** 560+ unused desktop/phone packages removed, `plymouth` splash & Linux penguin logo stripped, `qcom,fastrpc` blacklisted, `slpi` watchdog stopped → **`98%` idle CPU**, **`~360 MiB` RAM used / `4.8 GiB` available**.
- **Modern Docker stack:** `docker 29.x`, `overlayfs`, **`cgroup v2`**, `systemd`, `nftables` (ports `80`/`8080` open over Wi-Fi), optional **offline preloaded Portainer CE (`:9443` / `:9000`)**, native `ath10k` Wi-Fi with deterministic MAC.
- **Built-in touch & web dashboard (`poco_display`):** Wi-Fi scan/toggle (auto-connects last 2 SSIDs via NetworkManager), stats/thermals, Docker manager, software **double-tap to wake**, **`50–66%` bypass charge limit**, **Reboot to Android**, **Reboot**, **Reboot to Fastboot**, and **Power Off**.

---

## Warnings & Disclaimer (Read Before Flashing!)

> [!CAUTION]
> **Brick & Data-Loss Risk — Use at Your Own Risk.**
> Unlocking the bootloader and flashing low-level partitions (`boot`, `cache`, `userdata`, or microSD GPT tables) carries a real risk of **soft-bricking, bootloops, hard-bricking, or permanent data loss** if interrupted, flashed on the wrong device model, or flashed with corrupted files.

- **Device compatibility:** Tested **only** on **POCO F1 (`beryllium`) with the Tianma panel (`nt36672a-ts`)** and an **unlocked bootloader**. Do **not** flash on any other phone model.
- **Power & interruptions:** Keep battery charge **above 50%** (ideally plugged into a reliable charger/USB port). Never unplug, force-reboot, or pull the microSD card while flashing.
- **Permanent data loss:**
  - **Single Boot** permanently erases all Android `userdata` and `cache` on internal storage.
  - **Dual Boot** permanently erases the **entire microSD card**.
- **Mandatory off-device backups:** Always save a verified backup of your personal files and your stock/current `64 MiB` Android `boot` partition (`android_boot.img`), and consider backing up `efs`/`persist` in TWRP **off the phone** before proceeding.
- **Warranty & Android features:** Unlocking the bootloader voids manufacturer warranty and can affect Widevine, banking apps, or Play Integrity on Android.
- **24/7 battery & thermal safety:** Repurposing a smartphone as an always-on server stresses the lithium-ion battery and SoC. Even with the built-in `50–66%` charge cap, place the phone on a non-flammable surface with airflow, never cover it, check battery health regularly for swelling, and disconnect it immediately if it swells or overheats.
- **Security warning:** Fresh installs ship with default web dashboard credentials **`admin` / `12345`**. Change the password immediately under **Stats → Account**, set your **Portainer CE** admin password right after first boot, and **do not** expose port `80`, `8080`, `9000`, `9001`, or `9443` directly to the public internet without a VPN or reverse proxy.
- **No warranty:** This project is provided **"as is"**, without warranty of any kind. The authors and contributors are not responsible for bricked devices, damaged SD cards, battery damage, or lost data.

---

## Easiest Method: One-ZIP Interactive TWRP Installer (Recommended for Beginners)

Download **`poco-f1-pmos-installer-twrp.zip`** from [GitHub Releases](https://github.com/abhaykrishnan44/poco-f1-pmos-docker-server/releases/latest) — **no computer commands needed**:

1. Copy **`poco-f1-pmos-installer-twrp.zip`** to your POCO F1 (or microSD card).
2. Boot into **TWRP** (**Power + Volume Up**), tap **Install**, select `poco-f1-pmos-installer-twrp.zip`, and swipe to flash.
3. Follow the on-screen **Volume button** prompts:
   - **Step 1 — Choose boot mode:**
     - **Volume UP** → **Dual Boot (microSD card, keeps Android intact)** — automatically backs up your Android `boot.img`, partitions & formats the microSD card, installs postmarketOS, and flashes the 5-second boot menu.
     - **Volume DOWN** → **Single Boot (internal storage, WIPES Android data)** — formats `cache` (`/boot`) & `userdata` (`/`), installs postmarketOS, and flashes the logo-free single-boot image.
   - **Step 2 — Optional Portainer CE (preloaded offline!):**
     - **Volume UP** → **Install Portainer CE** — stages the preloaded `linux/arm64` `portainer/portainer-ce:lts` image and auto-starts it on first boot (**no internet required**). Firewall rule opens TCP `9000`/`9443` on Wi-Fi.
     - **Volume DOWN** → **Skip Portainer**.
   - **Step 3 — Confirm before erasing:**
     - **Volume UP** → Confirm & Install.
     - **Volume DOWN** → Cancel safely (no changes made).
4. Reboot. Connect Wi-Fi on the touchscreen **Wi-Fi** tab and open:
   - **Web Dashboard:** `http://<phone-ip>/` (or `:8080`) — default login **`admin` / `12345`** *(change it under **Stats → Account** immediately!)*
   - **Portainer CE** *(if selected)*: `https://<phone-ip>:9443` (or `http://<phone-ip>:9000`) — complete initial admin setup right away.

---

## Downloads (from [GitHub Releases](https://github.com/abhaykrishnan44/poco-f1-pmos-docker-server/releases/latest))

All release assets are **secret-free** (no SSH keys, no Wi-Fi passwords, no Android boot backups, no personal data):

- `poco-f1-pmos-installer-twrp.zip` — **all-in-one interactive TWRP installer** (Dual Boot + Single Boot, volume-button chooser, debloated Nura `v26.12`, `poco_display`, and optional **preloaded offline Portainer CE**)
- `poco-f1-pmos-dashboard-arm64` — standalone prebuilt `poco_display` binary (default login `admin` / `12345`)
- `SHA256SUMS.txt` — checksums for every file
- *(Manual individual assets are available on the [`v2.1-pmos` release](https://github.com/abhaykrishnan44/poco-f1-pmos-docker-server/releases/tag/v2.1-pmos): `poco-f1-nura-v26.12-debloated.zip`, `poco-f1-pmos-boot-single-logo-free.img`, `poco-f1-pmos-boot-single-twrp.zip`, `poco-f1-pmos-boot-menu-arm64`, `poco-f1-pmos-setup.sh`)*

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
   *(Pass `--install-portainer` to install Portainer CE on `:9443` / `:9000`, and/or `--install-portainer-agent` for Portainer Agent on `:9001`.)*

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
- Optional: run `sh setup-pmos.sh --install-portainer` (Portainer CE on `:9443` / `:9000`) or `docker run -d -p 9001:9001 --name portainer_agent --restart=always -v /var/run/docker.sock:/var/run/docker.sock -v /var/lib/docker/volumes:/var/lib/docker/volumes -v /:/host portainer/agent:latest` to manage it from an existing Portainer server.
- **Returning from Android:** hold **Power + Volume Down** for Fastboot and flash `local/pmos-dualboot.img` (or update your Magisk re-arm script to re-arm `pmos-dualboot.img`).

---

## Daily controls & troubleshooting

- **Screen wake:** double-tap anywhere (software DT2W) or press **Power**.
- **Power page:** **Reboot to Android**, **Reboot**, **Reboot to Fastboot**, **Power Off**.
- **Battery protection:** automatically caps `pmi8998-charger/current_max` to `100 mA` at `>= 66%` and resumes `1500 mA` at `<= 50%` (USB stays online).
- **Dashboard or Portainer not loading over Wi-Fi?** Check `/etc/nftables.d/52_poco_dash.nft` (and `53_portainer.nft`) exist and `systemctl status nftables`.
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

# Build the all-in-one interactive TWRP installer with offline Portainer CE
docker pull --platform linux/arm64 portainer/portainer-ce:lts
docker save portainer/portainer-ce:lts | gzip -6 > local/portainer-ce-arm64.tar.gz
bash scripts/build-all-in-one-twrp.sh \
  --boot-single local/boot-single.img \
  --boot-dual local/boot-dual.img \
  --rootfs-tgz local/rootfs.tar.gz \
  --boot-tgz local/boot.tar.gz \
  --portainer-tgz local/portainer-ce-arm64.tar.gz \
  --output local/poco-f1-pmos-installer-twrp.zip
```

## Repository layout
- `dashboard/src/poco_display.c` — DRM touchscreen + web dashboard, soft DT2W, `50–66%` bypass charge limit, NetworkManager Wi-Fi, Fastboot & Power Off
- `selector/menu_pmos.c` & `selector/pmos-dualboot-hook.sh` — native `7.1` 2-option DRM boot menu & initramfs hook
- `scripts/setup-pmos.sh` — one-shot post-install script (single or dual boot, `--debloat`, `--install-portainer`, `--install-portainer-agent`)
- `scripts/build-pmos-boot-img.sh` — builds logo-free `single` or `dualboot` `boot.img`
- `scripts/build-twrp-zip.sh` — wraps any `boot.img` into a verified TWRP-flashable ZIP
- `scripts/build-all-in-one-twrp.sh` — builds the interactive all-in-one TWRP ZIP (Dual/Single Boot + optional offline Portainer CE)
- `Dockerfile` — ARM64 build for `poco_display`
- `kernel/`, `rootfs/`, `selector/menu.c`, `selector/init` — legacy Alpine Linux `4.9.337` (NGK) sources kept for reference
- `HANDOVER.md` & `AGENTS.md` — verified hashes, live state, recovery, and safety rules
- `LICENSE` — MIT license (with GPL-2.0 notice for legacy `kernel/` sources)

---

## Credits

This project builds on the work of many open-source communities and maintainers:
- **[postmarketOS](https://postmarketos.org/)** & **Nura** — mainline Linux packaging, `mkinitfs`, and `xiaomi-beryllium` (`sdm845`) device support.
- **Qualcomm `sdm845` & Linux mainline contributors** — upstream kernel support (`7.1.0-rc1-sdm845`), `ath10k` Wi-Fi, `novatek-nvt-ts` touchscreen, and `pmi8998-charger` power management.
- **[Docker](https://www.docker.com/) / Moby / containerd** — container runtime and tooling.
- **[Portainer CE](https://www.portainer.io/)** — optional offline-preloaded container management web UI (`portainer/portainer-ce:lts`).
- **[Team Win Recovery Project (TWRP)](https://twrp.me/)** — recovery environment powering the interactive ZIP installer.
- **Alpine Linux**, **systemd**, **NetworkManager**, and **nftables** — core userspace, networking, and firewall stack.
- **NoGravity Kernel (NGK)** & the **Linux Kernel** community — basis for the legacy `4.9.337` kernel sources kept under `kernel/`.
- **[Home Assistant](https://www.home-assistant.io/)** & **[Kavita](https://www.kavitareader.com/)** — tested self-hosted container workloads.

## License

- Repository code, scripts, dashboard (`dashboard/`), boot menu (`selector/menu_pmos.c`), and documentation are licensed under the **[MIT License](LICENSE)** (`Copyright (c) 2026 abhaykrishnan44`).
- Legacy Linux `4.9.337` kernel sources under `kernel/` remain licensed under the **GNU General Public License v2.0** (see [`kernel/COPYING`](kernel/COPYING)).
- Prebuilt release images include third-party open-source software (postmarketOS / Nura, Linux kernel, Docker, Portainer CE, NetworkManager, nftables, systemd, etc.), each governed by its own upstream license.
