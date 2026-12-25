#!/bin/busybox ash
# Native 7.1 dual-boot menu: postmarketOS (default, zero flash writes) or Android.
if [ -x /usr/bin/poco-boot-menu ] && [ -e /dev/dri/card0 ]; then
    /usr/bin/poco-boot-menu
    choice=$?
    if [ "$choice" = 10 ]; then
        IMG=/sysroot/var/lib/poco/android_boot.img
        SHA_FILE=/sysroot/var/lib/poco/android_boot.sha256
        EXPECTED=2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7
        if [ -f "$SHA_FILE" ]; then
            NEW_EXP=$(awk 'NF {print $1; exit}' "$SHA_FILE")
            case "$NEW_EXP" in
                [0-9a-fA-F][0-9a-fA-F]*)
                    [ "${#NEW_EXP}" = 64 ] && EXPECTED="$NEW_EXP"
                    ;;
            esac
        fi
        BOOTDEV=
        for e in /sys/class/block/*/uevent; do
            if grep -q '^PARTNAME=boot$' "$e"; then
                BOOTDEV="/dev/$(sed -n 's/^DEVNAME=//p' "$e")"
                break
            fi
        done
        if [ -n "$BOOTDEV" ] && [ -b "$BOOTDEV" ] && [ -f "$IMG" ] &&
           [ "$(wc -c < "$IMG" | tr -d ' ')" = 67108864 ] &&
           [ "$(sha256sum "$IMG" | awk '{print $1}')" = "$EXPECTED" ]; then
            echo "[poco-dualboot] switching boot partition to Android..." > /dev/kmsg
            if dd if="$IMG" of="$BOOTDEV" bs=1048576 conv=fsync && sync &&
               [ "$(sha256sum "$BOOTDEV" | awk '{print $1}')" = "$EXPECTED" ]; then
                reboot -f
            fi
        fi
        echo "[poco-dualboot] Android switch failed; continuing to postmarketOS" > /dev/kmsg
    fi
fi
