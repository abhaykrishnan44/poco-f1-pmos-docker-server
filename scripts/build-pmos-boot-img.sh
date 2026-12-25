#!/bin/bash
# Repack an official postmarketOS/Nura v26.12 xiaomi-beryllium boot.img into either:
#   --mode single   : Clean logo-free direct boot into postmarketOS (no dual-boot menu)
#   --mode dualboot : Logo-free boot with native 7.1 2-option DRM menu (postmarketOS / Android)
#
# Usage:
#   bash scripts/build-pmos-boot-img.sh --boot /path/to/official-boot.img \
#       --mode single|dualboot --output local/pmos-out.img [--menu-bin /path/to/poco-boot-menu]
set -euo pipefail
cd "$(dirname "$0")/.."

BOOT_IN=""
MODE="single"
OUTPUT=""
MENU_BIN=""

while [ $# -gt 0 ]; do
    case "$1" in
        --boot) BOOT_IN=$2; shift 2 ;;
        --mode) MODE=$2; shift 2 ;;
        --output) OUTPUT=$2; shift 2 ;;
        --menu-bin) MENU_BIN=$2; shift 2 ;;
        -h|--help)
            echo "Usage: $0 --boot official-boot.img --mode single|dualboot --output out.img [--menu-bin poco-boot-menu]"
            exit 0
            ;;
        *) echo "Unknown arg: $1" >&2; exit 1 ;;
    esac
done

[ -f "$BOOT_IN" ] || { echo "ERROR: --boot file missing" >&2; exit 1; }
[ -n "$OUTPUT" ] || { echo "ERROR: --output required" >&2; exit 1; }
[ "$MODE" = "single" ] || [ "$MODE" = "dualboot" ] || { echo "ERROR: --mode must be single or dualboot" >&2; exit 1; }

if [ "$MODE" = "dualboot" ]; then
    if [ -z "$MENU_BIN" ] || [ ! -f "$MENU_BIN" ]; then
        echo "ERROR: --menu-bin /path/to/poco-boot-menu required for dualboot mode" >&2
        exit 1
    fi
fi

for cmd in python3 cpio zstd; do
    command -v "$cmd" >/dev/null 2>&1 || { echo "ERROR: missing required tool: $cmd" >&2; exit 1; }
done

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

python3 - "$BOOT_IN" "$TMP" << 'PY'
import pathlib, struct, sys
data = pathlib.Path(sys.argv[1]).read_bytes()
out = pathlib.Path(sys.argv[2])
if data[:8] != b"ANDROID!":
    raise SystemExit("Not an Android boot image")
ks, _, rs, _, ss, _, _, page, ver = struct.unpack_from("<9I", data, 8)
if page != 4096 or ss:
    raise SystemExit(f"Unsupported page={page} or second_size={ss}")
pad = lambda n: (n + page - 1) // page * page
(out / "header").write_bytes(data[:page])
(out / "kernel").write_bytes(data[page:page + ks])
(out / "ramdisk.zst").write_bytes(data[page + pad(ks):page + pad(ks) + rs])
PY

mkdir -p "$TMP/rd"
zstd -q -d -c "$TMP/ramdisk.zst" | (cd "$TMP/rd" && cpio -id --quiet)

# Strip plymouth splash from initramfs (prevents DRM master conflict with poco_display)
rm -rf "$TMP/rd/usr/bin/plymouth" "$TMP/rd/usr/bin/plymouthd" \
       "$TMP/rd/usr/lib/plymouth" "$TMP/rd/usr/lib/libply"*.so* \
       "$TMP/rd/usr/share/plymouth" "$TMP/rd/etc/plymouth"

if [ "$MODE" = "dualboot" ]; then
    cp "$MENU_BIN" "$TMP/rd/usr/bin/poco-boot-menu"
    chmod 755 "$TMP/rd/usr/bin/poco-boot-menu"
    mkdir -p "$TMP/rd/hooks-cleanup"
    cp selector/pmos-dualboot-hook.sh "$TMP/rd/hooks-cleanup/10-poco-dualboot.sh"
    chmod 755 "$TMP/rd/hooks-cleanup/10-poco-dualboot.sh"
fi

(cd "$TMP/rd" && find . | sort | cpio -o -H newc --quiet | zstd -q -T0 -19 -f -o "$TMP/new_ramdisk.zst")

python3 - "$TMP" "$OUTPUT" << 'PY'
import hashlib, pathlib, struct, sys
tmp = pathlib.Path(sys.argv[1])
out = pathlib.Path(sys.argv[2])
page = 4096
hdr = bytearray((tmp / "header").read_bytes())
kernel = (tmp / "kernel").read_bytes()
rd = (tmp / "new_ramdisk.zst").read_bytes()

cmdline = hdr[64:576].split(b"\0")[0].decode()
toks = [t for t in cmdline.split() if t not in ("splash", "plymouth.ignore-serial-consoles", "plymouth.prefer-fbcon")]
for t in ("logo.nologo", "quiet", "loglevel=3", "vt.global_cursor_default=0"):
    if t not in toks:
        toks.insert(0, t)
new_cmd = " ".join(toks)
assert len(new_cmd) < 512, "cmdline too long"
hdr[64:576] = new_cmd.encode().ljust(512, b"\0")
struct.pack_into("<I", hdr, 8, len(kernel))
struct.pack_into("<I", hdr, 16, len(rd))
digest = hashlib.sha1()
for part in (kernel, rd, b"", b""):
    digest.update(part)
    digest.update(struct.pack("<I", len(part)))
hdr[576:608] = digest.digest().ljust(32, b"\0")
pad = lambda d: d + bytes(-len(d) % page)
img = bytes(hdr) + pad(kernel) + pad(rd)
assert len(img) <= 67108864, f"boot image exceeds 64 MiB: {len(img)}"
out.parent.mkdir(parents=True, exist_ok=True)
out.write_bytes(img)
print(f"Wrote {out} ({len(img)} bytes)")
print(f"SHA-256: {hashlib.sha256(img).hexdigest()}")
print(f"cmdline: {new_cmd}")
PY
