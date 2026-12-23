#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
original=${1:?Usage: build-selector.sh /absolute/path/to/android-boot.img}
original=$(cd "$(dirname "$original")" && pwd)/$(basename "$original")
expected=2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7
[ "$(wc -c < "$original" | tr -d ' ')" = 67108864 ]
[ "$(shasum -a 256 "$original" | awk '{print $1}')" = "$expected" ]
[ "$(shasum -a 256 kernel/Image.gz | awk '{print $1}')" = 410ba18fe414e31773e3d1ecff25105a2eaa194d295da79830078f07d794a0be ]
mkdir -p local
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"; [ -z "${cid:-}" ] || docker rm "$cid" >/dev/null' EXIT
cp selector/{Dockerfile,early_init.c,init,menu.c,poco_display.c,usb-relay.c} "$tmp/"
gzip -n -c "$original" > "$tmp/android.img.gz"
docker build --platform linux/arm64 -t poco-f1-selector:local "$tmp"
cid=$(docker create --platform linux/arm64 poco-f1-selector:local)
docker cp "$cid:/menu-initramfs.cpio.gz" local/selector.cpio.gz
python3 scripts/pack-selector.py --original "$original" --kernel kernel/Image.gz \
    --ramdisk local/selector.cpio.gz --output local/selector.img
