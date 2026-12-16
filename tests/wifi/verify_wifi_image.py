#!/usr/bin/env python3
"""Verify packed wireless images against the baseline image and exact firmware inputs."""

import argparse
import hashlib
from pathlib import Path
import struct
import zlib


def require(condition, message):
    if not condition:
        raise ValueError(message)


def align(size, alignment):
    return (size + alignment - 1) & ~(alignment - 1)


def trustcache(data, el2_bytes):
    found = []
    for stage_size in (0x2000, 0x4000):
        offset = stage_size + align(el2_bytes, 64)
        if struct.unpack_from("<III", data, offset) == (1, 8, 2):
            count, = struct.unpack_from("<I", data, offset + 28)
            found.append((offset, 32 + 24 * count))
    require(len(found) == 1, "could not uniquely identify the merged TrustCache")
    offset, length = found[0]
    require(length <= 0x100000 and offset + length < len(data), "invalid TrustCache extent")
    return data[offset:offset + length], offset + align(length, 64)


def apple_dt(data):
    properties = {}

    def node(start, parent, depth):
        require(depth < 20 and start + 8 <= len(data), "invalid Apple DT node")
        nprops, nchildren = struct.unpack_from("<II", data, start)
        cursor = start + 8
        local = {}
        for _ in range(nprops):
            require(cursor + 36 <= len(data), "truncated Apple DT property")
            name, length = struct.unpack_from("<32sI", data, cursor)
            length &= 0x7fffffff
            cursor += 36
            require(cursor + length <= len(data), "truncated Apple DT value")
            local[name.split(b"\0", 1)[0].decode("ascii")] = data[cursor:cursor + length]
            cursor += align(length, 4)
        path = parent + "/" + local["name"].rstrip(b"\0").decode("ascii")
        properties[path] = local
        for _ in range(nchildren):
            cursor = node(cursor, path, depth + 1)
        return cursor

    return properties, node(0, "", 0)


def check_image(path, mem_gb, el2_bytes, kc_bytes, original_tc, firmware, expect_radio, expect_hcd, expect_scan, expect_dat1, expect_debug, expect_native):
    data = path.read_bytes()
    require(data[56:60] == b"ARM\x64", "invalid Stage-1 arm64 image magic")
    require(struct.unpack_from("<Q", data, 16)[0] == len(data), "Stage-1 image length mismatch")
    tc, dt_offset = trustcache(data, el2_bytes)
    require(tc == original_tc, "baseline TrustCache bytes changed")
    require(bytes.fromhex("671ee874076a55df595275f617aaf6d8f395cfc2") in tc[32:],
            "live candidate CDHash absent")
    nodes, dt_size = apple_dt(data[dt_offset:dt_offset + 0x80000])
    chosen = nodes["/device-tree/chosen"]
    boot_args = dt_offset + align(dt_size, 64)
    _, phys_base, managed_bytes, top_kd = struct.unpack_from("<4Q", data, boot_args + 8)
    dt_pa = 0x48200000
    require(struct.unpack_from("<I", data, boot_args + 0x68)[0] == dt_size, "boot_args DT size mismatch")
    dram_size = struct.unpack("<Q", chosen["dram-size"])[0]
    require(struct.unpack("<Q", chosen["dram-base"])[0] == phys_base, "inconsistent XNU memory base")
    require(struct.unpack("<QQ", nodes["/device-tree/memory"]["reg"]) == (phys_base, managed_bytes),
            "inconsistent XNU managed range")
    pram, pram_size = struct.unpack("<QQ", nodes["/device-tree/pram"]["reg"])
    expected_mem = {3: 0xbc000000, 7: 0x1bc000000}[mem_gb] - 0x500000
    require(managed_bytes == expected_mem and dram_size == managed_bytes + pram_size,
            "incorrect memory layout for requested --mem-gb")
    require(pram == phys_base + managed_bytes, "panic region overlaps managed memory")

    pa, size, binary_bytes, nvram_bytes, clm_bytes, checksum = struct.unpack("<QQIIII", chosen["pi5-wifi-firmware"])
    wifi_limit = 0x42ef0000 if expect_hcd else 0x42f00000
    require(0x40080000 + 0x10000 <= pa == 0x42e00000 < pa + size <= wifi_limit <= phys_base,
            "Wi-Fi range escapes the boot reservation")
    require(pa + size < min(dt_pa, pram, top_kd) and struct.unpack("<QQ", chosen["firmware-fdt"]) == (0, 0),
            "Wi-Fi range changed FDT or /pram setup")
    require((binary_bytes, nvram_bytes, clm_bytes) == tuple(map(len, firmware)), "incorrect blob sizes")
    kc_offset = boot_args + 0x1000
    require(data[kc_offset:kc_offset + 4] == b"\xcf\xfa\xed\xfe", "missing Mach-O kernel collection")
    wifi_offset = kc_offset + align(kc_bytes, 64)
    packed = data[wifi_offset:wifi_offset + size]
    require(packed == b"".join(firmware), "packed blobs differ")
    end = wifi_offset + align(size, 64)
    if expect_hcd:
        require("pi5-bluetooth-hcd" in chosen, "missing Bluetooth HCD descriptor")
        hcd_pa, hcd_size, hcd_crc, reserved = struct.unpack("<QQII", chosen["pi5-bluetooth-hcd"])
        require(hcd_pa == wifi_limit and hcd_pa + align(hcd_size, 64) <= 0x42f00000 <= phys_base,
                "Bluetooth payload overlaps Wi-Fi or managed memory")
        require(hcd_size == 63806 and hcd_crc == 0x4e8b3271 and reserved == 0,
                "incorrect HCD descriptor")
        hcd = data[end:end + hcd_size]
        require(zlib.crc32(hcd) == hcd_crc and hashlib.sha256(hcd).hexdigest() ==
                "51c45e77ddad91a19e96dc8fb75295b2087c279940df2634b23baf71b6dea42c",
                "packed HCD differs from the original embedded bytes")
        offset = 0
        op_count = 0
        while offset < len(hcd):
            require(len(hcd) - offset >= 3, "truncated HCD record header")
            op, length = struct.unpack_from("<HB", hcd, offset)
            offset += 3 + length
            op_count += 1
        require(offset == len(hcd) and op_count == 323 and op == 0xfc4e,
                "HCD record boundaries or launch command changed")
        end += align(hcd_size, 64)
        print(f"PASS mem{mem_gb}: Bluetooth HCD={hcd_pa:#x}+{hcd_size:#x} CRC32={hcd_crc:08x}, {op_count} records")
    require(len(data) == end, "unexpected trailing packed data")
    require(checksum == zlib.crc32(packed), "CRC32 mismatch")
    require(0x80000 + len(data) < 0x06000000, "staged image overlaps the mailbox buffer")
    args = data[boot_args + 0x6c:boot_args + 0x470].split(b"\0", 1)[0].split()
    require(args.count(b"pi5_wifi=1") == 1, "missing or duplicate opt-in argument")
    require(args.count(b"pi5_wifi_fw=1") == int(expect_radio), "unexpected radio opt-in argument")
    require(args.count(b"pi5_wifi_scan=1") == int(expect_scan), "unexpected passive scan argument")
    require(args.count(b"pi5_wifi_irq=1") == int(expect_dat1), "unexpected SDIO2 IRQ argument")
    require(args.count(b"pi5_wifi_debug=1") == int(expect_debug), "unexpected debug station argument")
    require(args.count(b"pi5_wifi_native=1") == int(expect_native), "unexpected native Wi-Fi argument")
    if expect_native:
        require(b"pi5_wifi_fw=1" in args and b"pi5_wifi_debug=1" not in args,
                "native Wi-Fi requires firmware and exclusive ownership")
        require(b"native scan station published (pi5_wifi_native=1)" in data[kc_offset:kc_offset + kc_bytes],
                "the image has the native argument without executable station code")
        print(f"PASS mem{mem_gb}: native IO80211 boot path present and selected")
    sdio = nodes.get("/device-tree/arm-io/sdio2")
    require((sdio is not None) == expect_dat1, "unexpected SDIO2 interrupt node")
    if sdio is not None:
        arm_io = nodes["/device-tree/arm-io"]
        cpu_base = struct.unpack_from("<Q", arm_io["ranges"], 8)[0]
        address, reg_size = struct.unpack("<QQ", sdio["reg"])
        require(cpu_base + address == 0x1001100000 and reg_size == 0x600, "wrong SDIO2 host registers")
        require(sdio["interrupt-parent"] == nodes["/device-tree/arm-io/gic"]["AAPL,phandle"] and
                struct.unpack("<II", sdio["interrupts"]) == (306, 1), "wrong SDIO2 GIC interrupt")
        print(f"PASS mem{mem_gb}: SDIO2 host={cpu_base + address:#x}, GIC INTID=306 level-high")
    print(f"PASS mem{mem_gb}: managed={phys_base:#x}+{managed_bytes:#x} /pram={pram:#x}+{pram_size:#x} "
          f"firmware={pa:#x}+{size:#x} AppleDT={dt_pa:#x}+{dt_size:#x} CRC32={checksum:08x}")
    print(f"SHA256 {hashlib.sha256(data).hexdigest()}  {path.resolve()}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--el2-bytes", type=int, required=True)
    parser.add_argument("--kc-bytes", type=int, required=True)
    parser.add_argument("--firmware-dir", type=Path, required=True)
    parser.add_argument("--mem3-image", type=Path, required=True)
    parser.add_argument("--mem7-image", type=Path, required=True)
    parser.add_argument("--expect-radio-firmware", action="store_true")
    parser.add_argument("--expect-bluetooth-hcd", action="store_true")
    parser.add_argument("--expect-passive-scan", action="store_true")
    parser.add_argument("--expect-dat1", action="store_true")
    parser.add_argument("--expect-debug", action="store_true")
    parser.add_argument("--expect-native", action="store_true")
    args = parser.parse_args()
    original_tc, _ = trustcache(args.baseline.read_bytes(), args.el2_bytes)
    firmware = [(args.firmware_dir / f"brcmfmac43455-sdio.{ext}").read_bytes() for ext in ("bin", "txt", "clm_blob")]
    for path, mem in ((args.mem3_image, 3), (args.mem7_image, 7)):
        check_image(path, mem, args.el2_bytes, args.kc_bytes, original_tc, firmware, args.expect_radio_firmware, args.expect_bluetooth_hcd,
                    args.expect_passive_scan, args.expect_dat1, args.expect_debug, args.expect_native)
    print(f"PASS baseline TrustCache byte-for-byte, SHA256 {hashlib.sha256(original_tc).hexdigest()}")


if __name__ == "__main__":
    main()
