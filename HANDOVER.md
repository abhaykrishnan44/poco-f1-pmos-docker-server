# POCO F1 postmarketOS Docker Server handover

> Repository: `abhaykrishnan44/poco-f1-pmos-docker-server` (renamed from `poco-f1-postmarketos-dualboot`).

## Current verified state (postmarketOS — active on `main`)

- **Device:** Rooted POCO F1 (`beryllium`), Tianma panel (`dsi_tianma_fhd_nt36672a_video_display`), Novatek touch (`nt36672a-ts` / `novatek-nvt-ts`).
- **OS:** postmarketOS / Nura `v26.12`, kernel `Linux xiaomi-beryllium 7.1.0-rc1-sdm845 #5-postmarketos-qcom-sdm845 SMP PREEMPT aarch64` (`systemd`).
- **Boot image (`boot` / `/dev/sde45`):** `pmos-native-menu-boot.img` (`28,098,560` bytes, SHA-256 `8fab7475c4f0304b6c91afcdfa8fc70ccb098272c176fd5bf928e1b9d9bec7c4`).
  - Logo-free / splash-free cmdline: `vt.global_cursor_default=0 loglevel=3 quiet logo.nologo console=ttyMSM0,115200 pmos_boot_uuid=952d6053-a3a7-4a52-85a7-98c5c25734e5 pmos_root_uuid=806f3de1-29b4-4b67-93e1-460d5f262db7 pmos_rootfsopts=defaults`.
  - Runs `selector/menu_pmos.c` (`/usr/bin/poco-boot-menu`) via `selector/pmos-dualboot-hook.sh` (`/hooks-cleanup/10-poco-dualboot.sh`):
    - **`postmarketOS` (`VolUp` or 5 s timeout):** continues straight to `switch_root` with **zero flash writes** to `boot`.
    - **`Android` (`VolDn` or tap):** verifies `/sysroot/var/lib/poco/android_boot.img` (`67,108,864` bytes, SHA-256 `2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7`), writes it to `PARTNAME=boot` with `conv=fsync`, verifies read-back SHA-256, and reboots into Android.
  - Previous non-menu native boot image: `pmos-native-boot.img` (`28,086,272` bytes, SHA-256 `ae4914818035c20b1dc9496f7fb0bb36aa456477952b7c2f0dfe37a0f4b8cdc4`).
- **SD card (`/dev/mmcblk0`, native GPT — no exFAT / no loop image):**
  - `mmcblk0p1` → `/boot` (`ext2`, `LABEL=pmOS_boot`, `UUID=952d6053-a3a7-4a52-85a7-98c5c25734e5`, `503.6M` total, `74.1M` used, `403.9M` free, `16%`).
  - `mmcblk0p2` → `/` (`ext4`, `LABEL=pmOS_root`, `UUID=806f3de1-29b4-4b67-93e1-460d5f262db7`, `28.6G` total, `955.9M` used, `26.2G` free, `3%`).
- **Cold-boot performance:**
  - Before native migration (exFAT + loop + plymouth): `20.89 s` kernel + `15.60 s` userspace = **`36.49 s`**.
  - After splash/service cleanup (still exFAT + loop): `20.03 s` kernel + `14.18 s` userspace = **`34.21 s`**.
  - **Native GPT `ext2`/`ext4` (current, without menu wait):** `4.59 s` kernel + `11.06 s` userspace = **`15.65 s`**.
  - **With 5 s boot menu:** ~`20–25 s` total to SSH ready.
- **Docker & networking:**
  - `docker 29.10.2`, `containerd`, `overlayfs`, `systemd` cgroup driver, **`CgroupVersion=2`**, **zero warnings**.
  - `nftables` (`1.1.7-r1`) + `nftables-systemd` installed and **enabled**; `/etc/nftables.d/51_docker.nft` loads on every boot.
  - Wi-Fi (`wlan0`, native `ath10k`) managed exclusively by **NetworkManager** (both `poco_display` and CLI use `nmcli`, preventing dual `wpa_supplicant` conflicts).
  - Stable deterministic MAC (`02:00:f0:45:17:9e` via `bootmac@wlan.service`) locked by `/etc/NetworkManager/conf.d/10-poco-stable-mac.conf` (`wifi.scan-rand-mac-address=no`, `wifi.cloned-mac-address=preserve`).
  - Last 2 SSIDs auto-connect with priority order (`Villa-21_iot` priority `20`, `Test` priority `10`), synced between NetworkManager and `/var/lib/poco/wifi_saved.conf`. Verified `-36 dBm` link (`1.1–5.1 ms` gateway, `17.3–20.5 ms` `1.1.1.1`, `0%` loss); bridge container `ping 1.1.1.1` verified cold-boot: **2/2 received, 0% loss (`33.1–37.6 ms`)**.
  - `poco_display`'s legacy Alpine `10.42.0.1` `apply_usb_failover()` is guarded by `is_alpine_usb_subnet()` so postmarketOS (`172.16.42.1/16`) never gets stray `lo` addresses or `usb0` `SNAT` rules.
- **Dashboard (`poco_display`):**
  - Deployed SHA-256: `f671514f8759f48eafc78530c76eb14372a493ba7804d809d3161f6c0d3fdb13` (`poco-display.service` enabled, `After=plymouth-quit.service`).
  - Portable backlight (`detect_backlight_dir()`: `/sys/class/backlight/backlight` scaled to `max_brightness / 2`) and battery (`qcom-battery` / `pmi8998-charger`).
  - Live `usb0` IP (`usb0_ip_or_default()`) used across touch UI, `/api/status`, and web UI (no hardcoded `10.42.0.2`).
  - **50–66% bypass charge limit (`enforce_charge_limit()`):** caps `pmi8998-charger/current_max` to `100000` (`100 mA`) at `>= 66%` (USB stays `online=1` while battery gently coasts down) and restores `1500000` at `<= 50%`. Only writes sysfs when the current value differs.
  - **Software double-tap to wake** (`uses_soft_dt2w()`): mainline `novatek-nvt-ts` has no `gesture_enable`/`KEY_WAKEUP` and is devlinked to the DSI panel; screen-off clears the framebuffer and sets backlight `brightness=0`/`bl_power=4` while keeping CRTC/DSI alive so `/dev/input/event3` detects two taps within `500 ms` / `220 px`.
  - Power page buttons: **Reboot to Android** (`/usr/sbin/poco-reboot-android` → `/var/lib/poco/android_boot.img`), **Reboot**, **Reboot to Fastboot** (`LINUX_REBOOT_CMD_RESTART2`, `"bootloader"`), and **Power Off** (`sync; /sbin/poweroff`).
- **Idle CPU, RAM & thermals:**
  - `/etc/modprobe.d/blacklist-fastrpc.conf` disables the failing `qcom,fastrpc` probe loop (`Assign memory protection call failed -22`).
  - `poco-stop-slpi.service` disables recovery and stops `remoteproc3` (`slpi`) at boot, preventing the 40-second SLPI watchdog crash loop caused by missing `/dev/fastrpc-adsp` (skipped `hexagonrpcd-adsp-{sensorspd,rootpd}.service` disabled).
  - Idle CPU: **`98–99%` idle**, load average **`0.30`** (and **`95%` idle** with Home Assistant + Kavita running).
  - Idle RAM (with Docker running): **`361 MiB` used / `4,860 MiB` available** (`5,542 MiB` total, `8,313 MiB` zram swap free).
  - Verified containers: **Home Assistant** (`:8123`, `HTTP 200`, `462 MiB` RAM, `0.00%` idle CPU, outbound HTTPS `200`) and **Kavita** (`:5000`, `healthy`, `HTTP 200`, `584 MiB` RAM, `2.80%` CPU); `3.4–3.5 GiB` host RAM available with both running, `22.0G` free on `/`.
  - Thermals: **`~39–44 °C`**.
- **Off-device backups (not in Git):**
  - Original SD personal data + boot images: `/Volumes/Macintosh_External/Backup_poco/SD` (`1.5G`, all 2,513 real files verified; `android_boot.img` `2a67f160...`).
  - Full live postmarketOS backup: `/Volumes/Macintosh_External/Backup_poco/pmos_live_backup/` (`pmos_boot.tar.gz` `71M`, `pmos_root.tar.gz` `480M`, both `gzip -t` verified).
  - Original Android boot backup on phone: `/var/lib/poco/android_boot.img` (`2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7`).
- **Known note:** Magisk's `/data/adb/poco-dualboot` copy in Android still holds an older 4.9 selector image until updated from Android; after booting Android you can return to postmarketOS via Fastboot (`fastboot flash boot local/pmos/pmos-native-menu-boot.img`) until that Magisk copy is replaced.

## Access

- **USB SSH:** `ssh root@172.16.42.1` (public-key auth, `PermitRootLogin prohibit-password`).
- **Wi-Fi SSH:** `ssh root@<wlan0-ip>` (DHCP assigned by NetworkManager).
- **Web dashboard:** `http://192.168.1.6/` (static Wi-Fi IP, ports `80`/`8080` allowed by `/etc/nftables.d/52_poco_dash.nft`) and `http://172.16.42.1/` (USB). Fresh installs default to **`admin` / `12345`** (saved in `/var/lib/poco/initial-web-password`); change it in **Stats → Account**.
- **Portainer Agent:** `https://192.168.1.6:9001` (`portainer_agent` container, `--restart=always`).

## Key commits on `main`

- `5bf1636` — Add native `7.1` 2-option postmarketOS/Android boot menu (`selector/menu_pmos.c`, `selector/pmos-dualboot-hook.sh`)
- `f41184f` — Replace obsolete Boot Menu button with Power Off on Power page
- `57970f7` — Add Boot Menu (Selector) button to Power page (superseded by `f41184f`)
- `7c49cb9` — Add soft DT2W, USB failover guard, and 3-option postmarketOS boot selector
- `3713522` — Add Reboot to Fastboot and portable backlight/`qcom-battery` support
- `6a97d23` — Legacy Alpine `4.9` milestone: NGK `deferred_probe` CPU loop fix, cold-boot Wi-Fi, notch/DT2W, Wi-Fi toggle

## Legacy Alpine Linux `4.9.337` (NGK) notes

Alpine was removed from the phone's SD card during the native postmarketOS migration, and its sources remain in the repository (`kernel/`, `rootfs/`, `scripts/`, `selector/menu.c`, `selector/init`) at commit `6a97d23`:
- Kernel `4.9.337-poco-docker #3` (`kernel/Image.gz`, SHA-256 `410ba18fe414e31773e3d1ecff25105a2eaa194d295da79830078f07d794a0be`, first-1 MiB guard `3bcd32acb87519b1bfd0c239cdb9360437c829dbb9f6bfdaa38d0b4cec1e1d51`).
- Patched `drivers/base/dd.c` deferred-probe loop and added cold-boot Wi-Fi (`rootfs/usr/sbin/poco-wifi-start`) via `irsc_util`, `/dev/uio0`, `selinuxfs` (permissive), `vndservicemanager`, `cnss-daemon`, and `/dev/subsys_modem` fd hold.
- Superseded by native postmarketOS (`7.1.0-rc1-sdm845`) for `cgroup v2`, native `ath10k` Wi-Fi, and ongoing upstream maintenance.

## Next optional work

- Update Magisk's `/data/adb/poco-dualboot` copy inside Android with `pmos-native-menu-boot.img` (`8fab7475...`) so booting Android automatically re-arms the postmarketOS menu.
- Deploy containers (Home Assistant, manga/anime reader, etc.) directly onto `/var/lib/docker` (`26.2G` free native `ext4`).
- Never publish raw boot backups, full partition dumps, private keys, Wi-Fi passwords, vendor binaries, or private transcripts.
