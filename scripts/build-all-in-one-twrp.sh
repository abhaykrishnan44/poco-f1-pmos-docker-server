#!/bin/bash
# Build an interactive, all-in-one TWRP-flashable ZIP for POCO F1 (beryllium) that lets
# beginners choose:
#   Step 1 - Boot mode:
#     - Volume UP   : Dual Boot (dedicated microSD card, keeps Android intact)
#     - Volume DOWN : Single Boot (internal storage, wipes Android userdata/cache)
#   Step 2 - Optional preloaded Portainer CE (when --portainer-tgz is provided):
#     - Volume UP   : Install Portainer CE offline (https://<ip>:9443 / http://<ip>:9000)
#     - Volume DOWN : Skip Portainer
#
# Usage:
#   bash scripts/build-all-in-one-twrp.sh \
#     --boot-single /path/to/single.img \
#     --boot-dual /path/to/dual.img \
#     --rootfs-tgz /path/to/rootfs.tar.gz \
#     --boot-tgz /path/to/boot.tar.gz \
#     [--portainer-tgz /path/to/portainer-ce-arm64.tar.gz] \
#     --output /path/to/poco-f1-pmos-installer-twrp.zip
set -euo pipefail

BOOT_SINGLE=""
BOOT_DUAL=""
ROOTFS_TGZ=""
BOOT_TGZ=""
PORTAINER_TGZ=""
OUT_ZIP=""

while [ $# -gt 0 ]; do
    case "$1" in
        --boot-single) BOOT_SINGLE=$2; shift 2 ;;
        --boot-dual) BOOT_DUAL=$2; shift 2 ;;
        --rootfs-tgz) ROOTFS_TGZ=$2; shift 2 ;;
        --boot-tgz) BOOT_TGZ=$2; shift 2 ;;
        --portainer-tgz) PORTAINER_TGZ=$2; shift 2 ;;
        --output) OUT_ZIP=$2; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 1 ;;
    esac
done

for f in "$BOOT_SINGLE" "$BOOT_DUAL" "$ROOTFS_TGZ" "$BOOT_TGZ"; do
    [ -f "$f" ] || { echo "ERROR: missing file: $f" >&2; exit 1; }
done
if [ -n "$PORTAINER_TGZ" ]; then
    [ -f "$PORTAINER_TGZ" ] || { echo "ERROR: missing file: $PORTAINER_TGZ" >&2; exit 1; }
fi
[ -n "$OUT_ZIP" ] || { echo "ERROR: --output required" >&2; exit 1; }

SHA_SINGLE=$(shasum -a 256 "$BOOT_SINGLE" | awk '{print $1}')
SZ_SINGLE=$(wc -c < "$BOOT_SINGLE" | tr -d ' ')
BLK_SINGLE=$(( (SZ_SINGLE + 4095) / 4096 ))

SHA_DUAL=$(shasum -a 256 "$BOOT_DUAL" | awk '{print $1}')
SZ_DUAL=$(wc -c < "$BOOT_DUAL" | tr -d ' ')
BLK_DUAL=$(( (SZ_DUAL + 4095) / 4096 ))

HAVE_PORTAINER=0
SHA_PORTAINER=""
SZ_PORTAINER="0"
if [ -n "$PORTAINER_TGZ" ]; then
    HAVE_PORTAINER=1
    SHA_PORTAINER=$(shasum -a 256 "$PORTAINER_TGZ" | awk '{print $1}')
    SZ_PORTAINER=$(wc -c < "$PORTAINER_TGZ" | tr -d ' ')
fi

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$TMP/META-INF/com/google/android"
cp "$BOOT_SINGLE" "$TMP/boot-single.img"
cp "$BOOT_DUAL" "$TMP/boot-dual.img"
cp "$ROOTFS_TGZ" "$TMP/rootfs.tar.gz"
cp "$BOOT_TGZ" "$TMP/boot.tar.gz"
ZIP_MEMBERS="META-INF boot-single.img boot-dual.img rootfs.tar.gz boot.tar.gz"
if [ "$HAVE_PORTAINER" = 1 ]; then
    cp "$PORTAINER_TGZ" "$TMP/portainer-ce-arm64.tar.gz"
    ZIP_MEMBERS="$ZIP_MEMBERS portainer-ce-arm64.tar.gz"
fi

cat > "$TMP/META-INF/com/google/android/update-binary" << EOF
#!/sbin/sh
OUTFD=\$2
ZIPFILE=\$3

SHA_SINGLE="$SHA_SINGLE"
SZ_SINGLE="$SZ_SINGLE"
BLK_SINGLE="$BLK_SINGLE"

SHA_DUAL="$SHA_DUAL"
SZ_DUAL="$SZ_DUAL"
BLK_DUAL="$BLK_DUAL"

HAVE_PORTAINER="$HAVE_PORTAINER"
SHA_PORTAINER="$SHA_PORTAINER"
SZ_PORTAINER="$SZ_PORTAINER"

BOOT_UUID="952d6053-a3a7-4a52-85a7-98c5c25734e5"
ROOT_UUID="806f3de1-29b4-4b67-93e1-460d5f262db7"

ui_print() {
    echo "ui_print \$1" > "/proc/self/fd/\$OUTFD"
    echo "ui_print" > "/proc/self/fd/\$OUTFD"
}

abort() {
    ui_print "ERROR: \$1"
    umount /tmp/pmos_boot /tmp/pmos_root 2>/dev/null || true
    exit 1
}

wait_vol_key() {
    while true; do
        EV=\$(getevent -qlc 1 2>/dev/null || getevent -qc 1 2>/dev/null || true)
        case "\$EV" in
            *KEY_VOLUMEUP*DOWN*|*"0001 0073 00000001"*)   echo "up"; return 0 ;;
            *KEY_VOLUMEDOWN*DOWN*|*"0001 0072 00000001"*) echo "down"; return 0 ;;
        esac
    done
}

find_part() {
    name=\$1
    for p in "/dev/block/bootdevice/by-name/\$name" "/dev/disk/by-partlabel/\$name"; do
        [ -b "\$p" ] && { echo "\$p"; return 0; }
    done
    return 1
}

format_ext2() {
    dev=\$1
    if command -v mkfs.ext2 >/dev/null 2>&1; then
        mkfs.ext2 -F -L pmOS_boot -U "\$BOOT_UUID" "\$dev" >/dev/null || abort "mkfs.ext2 failed"
    elif command -v mke2fs >/dev/null 2>&1; then
        mke2fs -t ext2 -F -L pmOS_boot -U "\$BOOT_UUID" "\$dev" >/dev/null || abort "mke2fs -t ext2 failed"
    else
        abort "Neither mkfs.ext2 nor mke2fs found in recovery"
    fi
}

format_ext4() {
    dev=\$1
    if command -v mkfs.ext4 >/dev/null 2>&1; then
        mkfs.ext4 -F -L pmOS_root -U "\$ROOT_UUID" "\$dev" >/dev/null || abort "mkfs.ext4 failed"
    elif command -v mke2fs >/dev/null 2>&1; then
        mke2fs -t ext4 -F -L pmOS_root -U "\$ROOT_UUID" "\$dev" >/dev/null || abort "mke2fs -t ext4 failed"
    else
        abort "Neither mkfs.ext4 nor mke2fs found in recovery"
    fi
}

extract_tar_gz() {
    member=\$1
    dest=\$2
    if tar --help 2>&1 | grep -q -- '--numeric-owner'; then
        unzip -p "\$ZIPFILE" "\$member" | tar --numeric-owner -C "\$dest" -xzf - || abort "Failed extracting \$member"
    else
        unzip -p "\$ZIPFILE" "\$member" | tar -C "\$dest" -xzf - || abort "Failed extracting \$member"
    fi
}

flash_verified_boot() {
    img_name=\$1
    exp_sha=\$2
    exp_sz=\$3
    blocks=\$4
    bootdev=\$5
    tmpimg=/tmp/poco-flash-boot.img
    unzip -p "\$ZIPFILE" "\$img_name" > "\$tmpimg" || abort "Failed extracting \$img_name"
    [ "\$(wc -c < "\$tmpimg" | tr -d ' ')" = "\$exp_sz" ] || abort "Size mismatch for \$img_name"
    [ "\$(sha256sum "\$tmpimg" | awk '{print \$1}')" = "\$exp_sha" ] || abort "Checksum mismatch for \$img_name"
    dd if="\$tmpimg" of="\$bootdev" bs=1048576 conv=fsync || abort "Failed writing boot partition"
    sync
    rb=\$(dd if="\$bootdev" bs=4096 count="\$blocks" 2>/dev/null | sha256sum | awk '{print \$1}')
    rm -f "\$tmpimg"
    [ "\$rb" = "\$exp_sha" ] || abort "Read-back mismatch on boot partition"
}

install_portainer_offline() {
    rootdir=\$1
    ui_print "Staging preloaded Portainer CE image (offline)..."
    mkdir -p "\$rootdir/var/lib/poco" "\$rootdir/etc/nftables.d" \
             "\$rootdir/usr/bin" "\$rootdir/etc/systemd/system/multi-user.target.wants"
    unzip -p "\$ZIPFILE" portainer-ce-arm64.tar.gz > "\$rootdir/var/lib/poco/portainer-ce-arm64.tar.gz" \
        || abort "Failed extracting portainer-ce-arm64.tar.gz"
    [ "\$(wc -c < "\$rootdir/var/lib/poco/portainer-ce-arm64.tar.gz" | tr -d ' ')" = "\$SZ_PORTAINER" ] \
        || abort "Size mismatch for portainer-ce-arm64.tar.gz"
    [ "\$(sha256sum "\$rootdir/var/lib/poco/portainer-ce-arm64.tar.gz" | awk '{print \$1}')" = "\$SHA_PORTAINER" ] \
        || abort "Checksum mismatch for portainer-ce-arm64.tar.gz"

    cat > "\$rootdir/etc/nftables.d/53_portainer.nft" << 'NFTEOF'
#!/usr/sbin/nft -f
table inet filter {
	chain input {
		iifname "wlan*" tcp dport { 9000, 9443 } accept comment "Allow Portainer CE over Wi-Fi"
	}
}
NFTEOF

    cat > "\$rootdir/usr/bin/poco-install-portainer" << 'PEOF'
#!/bin/sh
set -eu
TAR=/var/lib/poco/portainer-ce-arm64.tar.gz
STAMP=/var/lib/poco/portainer-installed
[ ! -f "\$STAMP" ] || exit 0
[ -f "\$TAR" ] || { echo "ERR \$TAR missing"; exit 1; }

i=0
until docker info >/dev/null 2>&1; do
    i=\$((i + 1))
    [ "\$i" -le 30 ] || { echo "ERR docker daemon not ready"; exit 1; }
    sleep 2
done

LOAD_OUT=\$(docker load -i "\$TAR")
IMG=\$(printf '%s\n' "\$LOAD_OUT" | sed -n 's/^Loaded image: //p' | head -n1)
[ -n "\$IMG" ] || IMG="portainer/portainer-ce:lts"

docker volume create portainer_data >/dev/null 2>&1 || true
docker rm -f portainer >/dev/null 2>&1 || true
docker run -d \
    --name portainer \
    --restart=always \
    -p 9000:9000 \
    -p 9443:9443 \
    -v /var/run/docker.sock:/var/run/docker.sock \
    -v portainer_data:/data \
    "\$IMG"

touch "\$STAMP"
rm -f "\$TAR"
systemctl disable poco-install-portainer.service >/dev/null 2>&1 || true
PEOF
    chmod 755 "\$rootdir/usr/bin/poco-install-portainer"

    cat > "\$rootdir/etc/systemd/system/poco-install-portainer.service" << 'SEOF'
[Unit]
Description=Load preloaded Portainer CE image on first boot
After=docker.service
Requires=docker.service
ConditionPathExists=!/var/lib/poco/portainer-installed
ConditionPathExists=/var/lib/poco/portainer-ce-arm64.tar.gz

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/bin/poco-install-portainer

[Install]
WantedBy=multi-user.target
SEOF
    ln -sf /etc/systemd/system/poco-install-portainer.service \
           "\$rootdir/etc/systemd/system/multi-user.target.wants/poco-install-portainer.service"
}

ui_print "========================================="
ui_print "  POCO F1 postmarketOS Docker Installer  "
ui_print "========================================="
ui_print "WARNING: Flashing partitions can BRICK"
ui_print "your device or ERASE data if interrupted"
ui_print "or used on the wrong model. Proceed at"
ui_print "your own risk! (beryllium ONLY)"
ui_print "-----------------------------------------"

DEV=\$(getprop ro.product.device)
[ "\$DEV" = "beryllium" ] || DEV=\$(getprop ro.build.product)
case "\$DEV" in
    beryllium|xiaomi-beryllium) ;;
    *) abort "Wrong device: '\$DEV' (expected beryllium)" ;;
esac

BOOTDEV=\$(find_part boot) || abort "boot partition not found"

ui_print "Step 1: Select boot mode (Volume keys):"
ui_print "  VOLUME UP   = Dual Boot (microSD card, keeps Android)"
ui_print "  VOLUME DOWN = Single Boot (internal storage, WIPES Android data)"
CHOICE=\$(wait_vol_key)

INSTALL_PORTAINER=0
if [ "\$HAVE_PORTAINER" = 1 ]; then
    ui_print "-----------------------------------------"
    ui_print "Step 2: Install Portainer CE (offline)?"
    ui_print "  VOLUME UP   = Install Portainer CE (:9443 / :9000)"
    ui_print "  VOLUME DOWN = Skip Portainer"
    [ "\$(wait_vol_key)" = "up" ] && INSTALL_PORTAINER=1
fi

if [ "\$CHOICE" = "up" ]; then
    ui_print "-----------------------------------------"
    ui_print "Selected: DUAL BOOT (microSD card)"
    if [ "\$INSTALL_PORTAINER" = 1 ]; then
        ui_print "Portainer CE: ENABLED (loads offline on first boot)"
    else
        ui_print "Portainer CE: SKIPPED"
    fi
    SD=/dev/block/mmcblk0
    [ -b "\$SD" ] || abort "No microSD card found at /dev/block/mmcblk0"
    ui_print "WARNING: ALL data on the microSD card will be ERASED!"
    ui_print "Keep phone charged (>50%) and DO NOT unplug or reboot."
    ui_print "  VOLUME UP   = Confirm & Install Dual Boot"
    ui_print "  VOLUME DOWN = Cancel (no changes)"
    [ "\$(wait_vol_key)" = "up" ] || abort "Cancelled by user."

    ui_print "Checking current boot image..."
    HAVE_AND_BACKUP=0
    if dd if="\$BOOTDEV" bs=4096 count=1 2>/dev/null | tr '\000' '\n' | grep -q 'pmos_root_uuid='; then
        ui_print "NOTE: boot already contains postmarketOS; skipping Android backup."
    else
        ui_print "Backing up current Android boot image..."
        dd if="\$BOOTDEV" of=/tmp/android_boot.img bs=1048576 || abort "Failed backing up boot"
        AND_SZ=\$(wc -c < /tmp/android_boot.img | tr -d ' ')
        [ "\$AND_SZ" = 67108864 ] || abort "Unexpected boot partition size: \$AND_SZ bytes"
        AND_SHA=\$(sha256sum /tmp/android_boot.img | awk '{print \$1}')
        HAVE_AND_BACKUP=1
    fi

    ui_print "Partitioning microSD card (512 MiB /boot + rest /)..."
    umount /external_sd /sdcard1 /dev/block/mmcblk0p* 2>/dev/null || true
    if command -v sgdisk >/dev/null 2>&1; then
        sgdisk --zap-all "\$SD" >/dev/null || abort "sgdisk zap failed"
        sgdisk -n 1:2048:+512M -c 1:pmOS_boot -n 2:0:0 -c 2:pmOS_root "\$SD" >/dev/null || abort "sgdisk partition failed"
        blockdev --rereadpt "\$SD" 2>/dev/null || true
    elif command -v parted >/dev/null 2>&1; then
        parted -s "\$SD" mklabel gpt || abort "parted mklabel failed"
        parted -s -a optimal "\$SD" mkpart pmOS_boot ext2 1MiB 513MiB || abort "parted p1 failed"
        parted -s -a optimal "\$SD" mkpart pmOS_root ext4 513MiB 100% || abort "parted p2 failed"
    else
        abort "Neither sgdisk nor parted found in TWRP"
    fi
    sleep 2
    [ -b /dev/block/mmcblk0p1 ] && [ -b /dev/block/mmcblk0p2 ] || abort "SD partitions did not appear"

    P_BOOT=/dev/block/mmcblk0p1
    P_ROOT=/dev/block/mmcblk0p2

    ui_print "Formatting microSD partitions..."
    format_ext2 "\$P_BOOT"
    format_ext4 "\$P_ROOT"

    mkdir -p /tmp/pmos_boot /tmp/pmos_root
    mount "\$P_BOOT" /tmp/pmos_boot || abort "Failed mounting /boot"
    mount "\$P_ROOT" /tmp/pmos_root || abort "Failed mounting /"

    ui_print "Extracting postmarketOS /boot..."
    extract_tar_gz boot.tar.gz /tmp/pmos_boot
    ui_print "Extracting postmarketOS / (may take 1-2 min)..."
    extract_tar_gz rootfs.tar.gz /tmp/pmos_root

    if [ "\$HAVE_AND_BACKUP" = 1 ]; then
        ui_print "Saving Android boot backup & checksum..."
        mkdir -p /tmp/pmos_root/var/lib/poco
        cp /tmp/android_boot.img /tmp/pmos_root/var/lib/poco/android_boot.img
        echo "\$AND_SHA  android_boot.img" > /tmp/pmos_root/var/lib/poco/android_boot.sha256
        rm -f /tmp/android_boot.img
    fi

    if [ "\$INSTALL_PORTAINER" = 1 ]; then
        install_portainer_offline /tmp/pmos_root
    fi

    sync
    umount /tmp/pmos_boot /tmp/pmos_root

    ui_print "Flashing dual-boot menu image..."
    flash_verified_boot "boot-dual.img" "\$SHA_DUAL" "\$SZ_DUAL" "\$BLK_DUAL" "\$BOOTDEV"
    ui_print "DONE! Reboot for 5s menu (default: postmarketOS, VolDn: Android)."
else
    ui_print "-----------------------------------------"
    ui_print "Selected: SINGLE BOOT (internal storage)"
    if [ "\$INSTALL_PORTAINER" = 1 ]; then
        ui_print "Portainer CE: ENABLED (loads offline on first boot)"
    else
        ui_print "Portainer CE: SKIPPED"
    fi
    P_BOOT=\$(find_part cache) || abort "cache partition not found"
    P_ROOT=\$(find_part userdata) || abort "userdata partition not found"
    ui_print "WARNING: Internal userdata & cache will be WIPED!"
    ui_print "Keep phone charged (>50%) and DO NOT unplug or reboot."
    ui_print "  VOLUME UP   = Confirm & Install Single Boot"
    ui_print "  VOLUME DOWN = Cancel (no changes)"
    [ "\$(wait_vol_key)" = "up" ] || abort "Cancelled by user."

    umount /data /cache "\$P_BOOT" "\$P_ROOT" 2>/dev/null || true
    ui_print "Formatting cache (/boot) and userdata (/)..."
    format_ext2 "\$P_BOOT"
    format_ext4 "\$P_ROOT"

    mkdir -p /tmp/pmos_boot /tmp/pmos_root
    mount "\$P_BOOT" /tmp/pmos_boot || abort "Failed mounting /boot"
    mount "\$P_ROOT" /tmp/pmos_root || abort "Failed mounting /"

    ui_print "Extracting postmarketOS /boot..."
    extract_tar_gz boot.tar.gz /tmp/pmos_boot
    ui_print "Extracting postmarketOS / (may take 1-2 min)..."
    extract_tar_gz rootfs.tar.gz /tmp/pmos_root

    if [ "\$INSTALL_PORTAINER" = 1 ]; then
        install_portainer_offline /tmp/pmos_root
    fi

    sync
    umount /tmp/pmos_boot /tmp/pmos_root

    ui_print "Flashing single-boot image..."
    flash_verified_boot "boot-single.img" "\$SHA_SINGLE" "\$SZ_SINGLE" "\$BLK_SINGLE" "\$BOOTDEV"
    ui_print "DONE! Reboot to start postmarketOS."
fi

ui_print "Default web dashboard login: admin / 12345"
ui_print "Change it in Stats -> Account after first login!"
if [ "\$INSTALL_PORTAINER" = 1 ]; then
    ui_print "Portainer CE will auto-start on first boot:"
    ui_print "  https://<phone-ip>:9443  (or http://<phone-ip>:9000)"
    ui_print "Create your Portainer admin account promptly!"
fi
exit 0
EOF
chmod 755 "$TMP/META-INF/com/google/android/update-binary"
cat > "$TMP/META-INF/com/google/android/updater-script" << 'EOF'
# Dummy file required by TWRP/edify
EOF

OUT_ABS="$(cd "$(dirname "$OUT_ZIP")" && pwd)/$(basename "$OUT_ZIP")"
rm -f "$OUT_ABS"
# shellcheck disable=SC2086
(cd "$TMP" && zip -q -0 -r "$OUT_ABS" $ZIP_MEMBERS)
echo "Created all-in-one TWRP zip: $OUT_ABS"
shasum -a 256 "$OUT_ABS"
