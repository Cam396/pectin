"""Release-specific compatibility settings for the translated 26B131 image.

Existing compatibility rules adapted from Cam396. See ACKNOWLEDGMENTS.md.
  Cortex-A76 lacks ARMv8.3-A FEAT_PAuth. Rewriting PAC*/AUT*/XPAC* to NOP/RET/BR/BLR
  and bypassing the corecrypto FIPS __TEXT_EXEC HMAC check provides architectural execution
  compatibility on ARMv8.2-A silicon, NOT cryptographic pointer integrity.
"""
from __future__ import annotations


import struct

VMA2_VIRT_BASE = 0xFFFFFE0007004000

CORECRYPTO_FIPS_PATCHES = (
    (0xFFFFFE0009D25118, 0x35002040),
    (0xFFFFFE0009D254C8, 0x35000280),
    (0xFFFFFE0009D254DC, 0x35000200),
)
FAIRPLAY_START_VA = 0xFFFFFE0008C62A60
FAIRPLAY_START_ORIG = 0xA9BE4FF4


def apply_version_rules(buf, counts):
    for va, exp in CORECRYPTO_FIPS_PATCHES:
        off_p = va - VMA2_VIRT_BASE
        if 0 <= off_p <= len(buf) - 4 and struct.unpack_from("<I", buf, off_p)[0] == exp:
            struct.pack_into("<I", buf, off_p, 0xD503201F)
            counts["fips"] += 1

    fp_off = FAIRPLAY_START_VA - VMA2_VIRT_BASE
    if 0 <= fp_off <= len(buf) - 8 and struct.unpack_from("<I", buf, fp_off)[0] == FAIRPLAY_START_ORIG:
        struct.pack_into("<II", buf, fp_off, 0x52800000, 0xD65F03C0)  # mov w0, #0; ret
        counts["fairplay"] += 1
