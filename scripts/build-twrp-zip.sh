#!/bin/bash
# Build a TWRP-flashable ZIP that flashes a boot.img to the POCO F1 (beryllium) boot partition.
# Includes device codename check and SHA-256 verification before and after flashing.
#
# Usage:
#   bash scripts/build-twrp-zip.sh /path/to/boot.img [output.zip]
set -euo pipefail

BOOT_IMG=${1:?Usage: build-twrp-zip.sh /path/to/boot.img [output.zip]}
OUT_ZIP=${2:-poco-f1-pmos-boot-twrp.zip}

[ -f "$BOOT_IMG" ] || { echo "ERROR: boot image not found: $BOOT_IMG" >&2; exit 1; }
SIZE=$(wc -c < "$BOOT_IMG" | tr -d ' ')
if [ "$SIZE" -lt 1048576 ] || [ "$SIZE" -gt 67108864 ]; then
    echo "ERROR: unexpected boot image size: $SIZE bytes (expected 1..64 MiB)" >&2
    exit 1
fi

SHA=$(shasum -a 256 "$BOOT_IMG" | awk '{print $1}')
BLOCKS=$(( (SIZE + 4095) / 4096 ))

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$TMP/META-INF/com/google/android"
cp "$BOOT_IMG" "$TMP/boot.img"

cat > "$TMP/META-INF/com/google/android/update-binary" << EOF
#!/sbin/sh
OUTFD=\$2
ZIPFILE=\$3
EXPECTED_SHA="$SHA"
EXPECTED_SIZE="$SIZE"
BLOCKS="$BLOCKS"

ui_print() {
    echo "ui_print \$1" > "/proc/self/fd/\$OUTFD"
    echo "ui_print" > "/proc/self/fd/\$OUTFD"
}

abort() {
    ui_print "ERROR: \$1"
    exit 1
}

ui_print "POCO F1 postmarketOS Boot Installer"
ui_print "----------------------------------"

DEV=\$(getprop ro.product.device)
[ "\$DEV" = "beryllium" ] || DEV=\$(getprop ro.build.product)
case "\$DEV" in
    beryllium|xiaomi-beryllium) ;;
    *) abort "Wrong device: '\$DEV' (expected beryllium)" ;;
esac

BOOTDEV=/dev/block/bootdevice/by-name/boot
[ -b "\$BOOTDEV" ] || BOOTDEV=/dev/disk/by-partlabel/boot
[ -b "\$BOOTDEV" ] || abort "boot partition block device not found"

TMPIMG=/tmp/poco-pmos-boot.img
unzip -p "\$ZIPFILE" boot.img > "\$TMPIMG" || abort "Failed extracting boot.img"

ACT_SIZE=\$(wc -c < "\$TMPIMG" | tr -d ' ')
[ "\$ACT_SIZE" = "\$EXPECTED_SIZE" ] || abort "Size mismatch: \$ACT_SIZE != \$EXPECTED_SIZE"

ACT_SHA=\$(sha256sum "\$TMPIMG" | awk '{print \$1}')
[ "\$ACT_SHA" = "\$EXPECTED_SHA" ] || abort "SHA-256 mismatch: \$ACT_SHA"

ui_print "Verified boot.img (\$ACT_SIZE bytes). Flashing..."
dd if="\$TMPIMG" of="\$BOOTDEV" bs=1048576 conv=fsync || abort "dd write failed"
sync

READBACK=\$(dd if="\$BOOTDEV" bs=4096 count="\$BLOCKS" 2>/dev/null | sha256sum | awk '{print \$1}')
rm -f "\$TMPIMG"
[ "\$READBACK" = "\$EXPECTED_SHA" ] || abort "Read-back verification failed: \$READBACK"

ui_print "SUCCESS! Read-back SHA-256 matched."
ui_print "Reboot system to start postmarketOS."
exit 0
EOF
chmod 755 "$TMP/META-INF/com/google/android/update-binary"

cat > "$TMP/META-INF/com/google/android/updater-script" << 'EOF'
# Dummy file required by TWRP/edify
EOF

OUT_ABS="$(cd "$(dirname "$OUT_ZIP")" && pwd)/$(basename "$OUT_ZIP")"
rm -f "$OUT_ABS"
(cd "$TMP" && zip -q -r "$OUT_ABS" META-INF boot.img)

echo "Created TWRP zip: $OUT_ABS"
shasum -a 256 "$OUT_ABS"
