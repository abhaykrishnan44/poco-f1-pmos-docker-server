#!/bin/bash
set -euo pipefail
cd /src
[ "$(git -c safe.directory=/src rev-parse HEAD)" = 294d27e2ffbd55dc78db0a5b4ad59eea9373c706 ]
git -c safe.directory=/src diff --quiet
python3 /project/scripts/prepare-kernel.py
cp /project/kernel/config /build/.config
make O=/build ARCH=arm64 LLVM=1 CROSS_COMPILE=aarch64-linux-gnu- CROSS_COMPILE_ARM32=arm-linux-gnueabi- olddefconfig
make -j"${JOBS:-8}" O=/build ARCH=arm64 LLVM=1 CROSS_COMPILE=aarch64-linux-gnu- \
    CROSS_COMPILE_ARM32=arm-linux-gnueabi- DTC_EXT=/usr/bin/dtc \
    CONFIG_SECTION_MISMATCH_WARN_ONLY=y KCFLAGS=-w Image.gz
