#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p local
for volume in poco-f1-kernel-src poco-f1-kernel-out; do
    if docker volume inspect "$volume" >/dev/null 2>&1; then
        echo "Volume $volume already exists. Archive it before removing it." >&2
        exit 1
    fi
done
docker build --platform linux/amd64 -t poco-alpine-kbuild -f kernel/Dockerfile.kbuild-base kernel
docker build --platform linux/amd64 -t poco-kbuild -f kernel/Dockerfile.poco-kbuild kernel
docker volume create poco-f1-kernel-src >/dev/null
docker volume create poco-f1-kernel-out >/dev/null
docker run --rm --platform linux/amd64 -v poco-f1-kernel-src:/src poco-kbuild \
    sh -c 'git clone https://github.com/Pierre2324/NGK_android_kernel_xiaomi_sdm845.git /src && git -C /src checkout --detach 294d27e2ffbd55dc78db0a5b4ad59eea9373c706'
docker run --rm --platform linux/amd64 -v poco-f1-kernel-src:/src \
    -v poco-f1-kernel-out:/build -v "$PWD:/project:ro" \
    poco-kbuild bash /project/scripts/build-kernel-in-container.sh
cid=$(docker create --platform linux/amd64 -v poco-f1-kernel-out:/build poco-kbuild true)
trap 'docker rm "$cid" >/dev/null' EXIT
docker cp "$cid:/build/arch/arm64/boot/Image.gz" local/rebuilt-Image.gz
echo 'Rebuilt kernel is in local/rebuilt-Image.gz'
echo 'It requires separate validation and recovery-guard updates before use.'
