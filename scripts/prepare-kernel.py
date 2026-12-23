#!/usr/bin/env python3
"""Apply the build compatibility edits to a fresh NGK checkout."""
from pathlib import Path
p = Path("/src")
m = p / "Makefile"
s = m.read_text()
s = s.replace("LDFLAGS += -fuse-ld=gold", "")
s = s.replace("-mtune=cortex-a55 -mcpu=cortex-a55+crc+crypto+fp16+simd+sve", "")
m.write_text(s)
ksu = p / "drivers/kernelsu"
if ksu.is_symlink():
    ksu.unlink()
    f = p / "drivers/Makefile"
    f.write_text(f.read_text().replace("obj-y += kernelsu/", ""))
for name in ("fs/open.c", "fs/read_write.c", "fs/stat.c", "fs/exec.c"):
    f = p / name
    f.write_text("".join(line for line in f.read_text().splitlines(keepends=True)
                         if not (line.lstrip().startswith("ksu_handle_") and line.rstrip().endswith(");"))))
f = p / "arch/arm64/kernel/cpu_errata.c"
s = f.read_text()
needle = "\t\tMIDR_ALL_VERSIONS(MIDR_KRYO3G)"
if needle in s:
    start = s.index(needle)
    end = s.index("\t\tERRATA_MIDR_RANGE_LIST(arm64_bp_harden_smccc_cpus)", start)
    section = s[start:end].replace("MIDR_ALL_VERSIONS(MIDR_KRYO3G)", "ERRATA_MIDR_ALL_VERSIONS(MIDR_KRYO3G)")
    section = section.replace("MIDR_ALL_VERSIONS(MIDR_KRYO2XX_GOLD)", "ERRATA_MIDR_ALL_VERSIONS(MIDR_KRYO2XX_GOLD)")
    section = section.replace("MIDR_ALL_VERSIONS(MIDR_BRCM_VULCAN),\n\t\tERRATA_MIDR_ALL_VERSIONS", "ERRATA_MIDR_ALL_VERSIONS")
    s = s[:start] + section.replace(".enable =", ".cpu_enable =") + s[end:]
    f.write_text(s)
f = p / "drivers/soc/qcom/msm_bus/msm_bus_rules.c"
s = f.read_text()
if "#define CREATE_TRACE_POINTS" not in s:
    f.write_text(s.replace("#include <trace/events/trace_msm_bus.h>",
                           "#define CREATE_TRACE_POINTS\n#include <trace/events/trace_msm_bus.h>"))
f = p / "drivers/input/touchscreen/focaltech_touch/focaltech_config.h"
f.write_text(f.read_text().replace("#define FTS_TEST_EN                             1",
                                  "#define FTS_TEST_EN                             0"))
# Fix NGK infinite deferred_probe_work_func loop (pins a big core at 100% when
# audio devices stay deferred waiting for ADSP).
f = p / "drivers/base/dd.c"
s = f.read_text()
bad = (
    "\t/* Keep going if probe deferral is needed after late_initcall */\n"
    "\tif (driver_deferred_probe_enable &&\n"
    "\t\t!list_empty(&deferred_probe_pending_list))\n"
    "\t\tdriver_deferred_probe_trigger();\n"
)
if bad in s:
    f.write_text(s.replace(bad, ""))
