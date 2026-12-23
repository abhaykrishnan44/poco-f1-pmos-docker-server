#!/usr/bin/env python3
"""Pack the tested selector layout using a locally supplied Android boot image."""
import argparse
import hashlib
import struct
import zlib
from pathlib import Path

p = argparse.ArgumentParser()
for name in ("original", "kernel", "ramdisk", "output"):
    p.add_argument("--" + name, required=True, type=Path)
a = p.parse_args()
original = a.original.read_bytes()
expected = "2a67f16029a83aba7a629914fc1ed6adc0d8cb06f688828fe46b85942aa596c7"
if len(original) != 67108864 or hashlib.sha256(original).hexdigest() != expected:
    raise SystemExit("Original boot image does not match the tested device profile")
ks, _, ss = (struct.unpack_from("<I", original, x)[0] for x in (8, 16, 24))
page = struct.unpack_from("<I", original, 36)[0]
version = struct.unpack_from("<I", original, 40)[0]
if original[:8] != b"ANDROID!" or page != 4096 or version != 1 or ss:
    raise SystemExit("Unsupported boot header")
decoder = zlib.decompressobj(31)
decoder.decompress(original[page:page + ks])
if not decoder.eof or not decoder.unused_data:
    raise SystemExit("Missing appended device tree")
kernel = a.kernel.read_bytes() + decoder.unused_data
ramdisk = a.ramdisk.read_bytes()
zlib.decompress(kernel, 31)
zlib.decompress(ramdisk, 31)
if hashlib.sha256(kernel[:1048576]).hexdigest() != "3bcd32acb87519b1bfd0c239cdb9360437c829dbb9f6bfdaa38d0b4cec1e1d51":
    raise SystemExit("Kernel does not match selector recovery guard")
header = bytearray(original[:page])
struct.pack_into("<I", header, 8, len(kernel))
struct.pack_into("<I", header, 16, len(ramdisk))
cmdline = header[64:576].split(b"\0")[0] + b" rdinit=/init poco_ncm_selector=1"
if len(cmdline) >= 512:
    raise SystemExit("Command line too long")
header[64:576] = cmdline.ljust(512, b"\0")
header[608:1632] = bytes(1024)
digest = hashlib.sha1()
for data in (kernel, ramdisk, b"", b""):
    digest.update(data)
    digest.update(struct.pack("<I", len(data)))
header[576:608] = digest.digest().ljust(32, b"\0")
def pad(data):
    return data + bytes(-len(data) % page)
image = bytes(header) + pad(kernel) + pad(ramdisk)
if len(image) > len(original):
    raise SystemExit("Image exceeds boot partition")
with a.output.open("xb") as out:
    out.write(image.ljust(len(original), b"\0"))
print(a.output, hashlib.sha256(a.output.read_bytes()).hexdigest())
