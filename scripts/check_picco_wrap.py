"""
PlatformIO pre-build script: a Picco build must link with the A/B loader's
write-permission wrap.

src/network/PiccoLoader.cpp defines __wrap_esp_partition_main_flash_region_safe
for FREEINK_DEVICE_PICCO builds. Without -Wl,--wrap=esp_partition_main_flash_region_safe
the linker drops it without a word, and writes to the inactive copy abort on the
device only when an update runs. This check makes that a build error instead.
"""

import sys

WRAP_FLAG = "--wrap=esp_partition_main_flash_region_safe"
PICCO_DEFINE = "-DFREEINK_DEVICE_PICCO"


def check(env):
    flags = env.GetProjectOption("build_flags", "")
    if isinstance(flags, (list, tuple)):
        flags = " ".join(flags)
    if PICCO_DEFINE in flags and WRAP_FLAG not in flags:
        sys.stderr.write(
            f"ERROR [check_picco_wrap.py]: env '{env['PIOENV']}' defines FREEINK_DEVICE_PICCO "
            f"but its build_flags lack -Wl,{WRAP_FLAG} (see docs/picco-ab-updates.md).\n"
        )
        env.Exit(1)


# PlatformIO/SCons entry point: Import and env are SCons builtins injected at runtime.
Import("env")  # noqa: F821  # type: ignore[name-defined]
check(env)  # noqa: F821  # type: ignore[name-defined]
