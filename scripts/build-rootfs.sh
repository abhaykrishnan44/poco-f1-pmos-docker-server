#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
pub=${1:?Usage: build-rootfs.sh /path/to/your-public-key.pub}
[ -f local/selector.img ] || { echo 'Build selector first' >&2; exit 1; }
ssh-keygen -lf "$pub" >/dev/null
grep -Eq '^ssh-ed25519 [A-Za-z0-9+/=]+( |$)' "$pub" || { echo 'Expected an Ed25519 public key' >&2; exit 1; }
[ "$(wc -l < "$pub" | tr -d ' ')" = 1 ] || exit 1
cp "$pub" local/authorized_keys
docker build --platform linux/arm64 -t poco-f1-alpine:local .
cid=$(docker create --platform linux/arm64 poco-f1-alpine:local)
trap 'docker rm "$cid" >/dev/null' EXIT
docker export -o local/rootfs.tar "$cid"
docker run --rm --platform linux/arm64 -v "$PWD/local:/out" -v "$PWD/scripts:/scripts:ro" \
    alpine:3.20 sh /scripts/make-ext4.sh
