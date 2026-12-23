#!/system/bin/sh
# Magisk late-start service. Re-arm the selector after Android has booted.
# Disable by removing this file from /data/adb/service.d.
BASE=/data/adb/poco-dualboot
ANDROID=2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7
SELECTOR=__SELECTOR_SHA__
BOOT=/dev/block/by-name/boot
[ "$(id -u)" = 0 ] && [ "$(getprop ro.product.device)" = beryllium ] || exit 1
for n in $(seq 1 180); do
    [ "$(getprop sys.boot_completed)" = 1 ] && break
    sleep 1
done
[ "$(getprop sys.boot_completed)" = 1 ] && [ -b "$BOOT" ] || exit 1
file_sha256() { sha256sum "$1" | awk '{print $1}'; }
current=$(file_sha256 "$BOOT")
[ "$current" = "$SELECTOR" ] && exit 0
[ "$current" = "$ANDROID" ] || exit 1
[ -f "$BASE/selector.img" ] && [ -f "$BASE/android.img" ] || exit 1
[ "$(wc -c < "$BASE/selector.img" | tr -d ' ')" = 67108864 ] &&
[ "$(wc -c < "$BASE/android.img" | tr -d ' ')" = 67108864 ] &&
[ "$(file_sha256 "$BASE/selector.img")" = "$SELECTOR" ] &&
[ "$(file_sha256 "$BASE/android.img")" = "$ANDROID" ] || exit 1
# Require the matching SD recovery marker and backup for the boot menu.
SD=__SD_ROOT__
[ "$(cat "$SD/selector-boot-sha256" 2>/dev/null)" = "$SELECTOR" ] &&
[ -f "$SD/android_boot.img" ] &&
[ "$(file_sha256 "$SD/android_boot.img")" = "$ANDROID" ] || exit 1
if dd if="$BASE/selector.img" of="$BOOT" bs=1048576 conv=fsync &&
   sync && [ "$(file_sha256 "$BOOT")" = "$SELECTOR" ]; then
    exit 0
fi
# Attempt recovery without rebooting if the write or verification failed.
dd if="$BASE/android.img" of="$BOOT" bs=1048576 conv=fsync
sync
[ "$(file_sha256 "$BOOT")" = "$ANDROID" ] || exit 2
exit 1
