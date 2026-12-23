#!/bin/sh
set -eu
[ ! -e /out/rootfs.ext4 ] || { echo 'Refusing to overwrite rootfs.ext4' >&2; exit 1; }
apk add --no-cache e2fsprogs e2fsprogs-extra tar
mkdir /tmp/rootfs
tar -xpf /out/rootfs.tar -C /tmp/rootfs --exclude='dev/*' --exclude='proc/*' --exclude='sys/*'
mkdir -p /tmp/rootfs/dev /tmp/rootfs/proc /tmp/rootfs/sys /tmp/rootfs/mnt/poco-sd
truncate -s 8G /out/rootfs.ext4
mkfs.ext4 -q -F -L poco-linux -O ^64bit,^metadata_csum,^orphan_file -d /tmp/rootfs /out/rootfs.ext4
e2fsck -fn /out/rootfs.ext4
