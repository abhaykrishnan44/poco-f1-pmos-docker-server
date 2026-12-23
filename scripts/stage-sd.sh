#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
original=${1:?Usage: stage-sd.sh /path/to/android-boot.img /Volumes/CARD/poco-f1-alpine}
dest=${2:?Specify a new directory on the SD card}
[ -f local/selector.img ] && [ -f local/rootfs.ext4 ]
[ "$(shasum -a 256 "$original" | awk '{print $1}')" = 2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7 ]
[ ! -e "$dest" ] || { echo 'Refusing to overwrite existing SD data' >&2; exit 1; }
mkdir -p "$dest"
cp "$original" "$dest/android_boot.img"
cp local/rootfs.ext4 "$dest/rootfs.ext4"
shasum -a 256 local/selector.img | awk '{print $1}' > "$dest/selector-boot-sha256"
cp "$dest/selector-boot-sha256" "$dest/persistent-boot-sha256"
sync
echo 'SD files staged. Verify the card is mounted on Android before installation.'
