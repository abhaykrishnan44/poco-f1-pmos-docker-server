#!/system/bin/sh
# Run as root from Android with the actual SD mount path as the first argument.
set -eu
SD=${1:?Pass /mnt/media_rw/VOLUME/poco-f1-alpine}
case "$SD" in /mnt/media_rw/*/poco-f1-alpine) ;; *) exit 1 ;; esac
case "$SD" in *[!a-zA-Z0-9_./-]*|*..*) exit 1 ;; esac
T=$(cd "$(dirname "$0")" && pwd)
BASE=/data/adb/poco-dualboot
SERVICE=/data/adb/service.d/poco-selector-rearm.sh
BOOT=/dev/block/by-name/boot
ANDROID=2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7
sha() { sha256sum "$1" | awk '{print $1}'; }
[ "$(id -u)" = 0 ] && [ "$(getprop ro.product.device)" = beryllium ] &&
[ "$(getprop sys.boot_completed)" = 1 ] && [ -b "$BOOT" ] || exit 1
[ "$(sha "$BOOT")" = "$ANDROID" ] && [ "$(sha "$T/android.img")" = "$ANDROID" ] &&
[ "$(sha "$SD/android_boot.img")" = "$ANDROID" ] && [ -f "$SD/rootfs.ext4" ] || exit 1
SELECTOR=$(sha "$T/selector.img")
[ "$(wc -c < "$T/selector.img" | tr -d ' ')" = 67108864 ] &&
[ "$(cat "$SD/selector-boot-sha256")" = "$SELECTOR" ] &&
[ "$(cat "$SD/persistent-boot-sha256")" = "$SELECTOR" ] || exit 1
[ ! -e "$BASE" ] && [ ! -e "$SERVICE" ] || { echo 'Existing installation; stop and review' >&2; exit 1; }
echo 'This writes the boot partition and installs a Magisk re-arm service.'
printf 'Type INSTALL to continue: '
read -r answer
[ "$answer" = INSTALL ] || exit 1
mkdir -p "$BASE" /data/adb/service.d
chmod 700 "$BASE"
cp "$T/android.img" "$BASE/android.img"
cp "$T/selector.img" "$BASE/selector.img"
chmod 600 "$BASE/"*.img
sed -e "s|__SELECTOR_SHA__|$SELECTOR|g" -e "s|__SD_ROOT__|$SD|g" \
    "$T/rearm-template.sh" > "$SERVICE"
chmod 700 "$SERVICE"
sync
[ "$(sha "$BOOT")" = "$ANDROID" ] || { rm "$SERVICE"; exit 1; }
if dd if="$BASE/selector.img" of="$BOOT" bs=1048576 conv=fsync && sync &&
   [ "$(sha "$BOOT")" = "$SELECTOR" ]; then
    echo 'Selector installed and verified. Reboot when ready.'
    exit 0
fi
rm -f "$SERVICE"
dd if="$BASE/android.img" of="$BOOT" bs=1048576 conv=fsync
sync
[ "$(sha "$BOOT")" = "$ANDROID" ] || { echo 'Rollback failed. Use fastboot recovery.' >&2; exit 2; }
echo 'Write failed. Original boot restored.' >&2
exit 1
