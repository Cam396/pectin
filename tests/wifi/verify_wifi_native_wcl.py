#!/usr/bin/env python3
"""Verify the WCL wire layouts and integration points for native Wi-Fi."""

import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "kernel/interfaces"))
from bindings import segments_of, file_offset_for, load_symbols


PROBES = {
    "__ZN14WCLScanManager11sendRequestEP14WCLScanRequest": (
        (0x148, 0x52803721, "scan selector 441"),
        (0x154, 0x5282AA04, "scan request size 0x1550"),
    ),
    "__ZN14WCLJoinManager27handleSendCandidateToDriverEPv": (
        (0x368, 0x52803741, "associate selector 442"),
        (0x374, 0x5280DF84, "associate request size 0x6fc"),
    ),
    "__ZN23AppleBCMWLANJoinAdapter11performJoinEP25apple80211AssocCandidates": (
        (0x03E4, 0x7941AA61, "association IE length at 0xd4"),
        (0x03E8, 0x91035A60, "association IE bytes at 0xd6"),
        (0x0818, 0xB9401675, "association upper auth at 0x14"),
        (0x14F0, 0xB9401E68, "SSID length at 0x1c"),
        (0x1508, 0x91008261, "SSID bytes at 0x20"),
        (0x1520, 0xB9421668, "candidate count at 0x214"),
        (0x152C, 0x91086269, "candidates start at 0x218"),
        (0x16DC, 0x9B082708, "candidate chanspec indexed at stride 18"),
        (0x179C, 0xB9400509, "candidate BSSID at entry + 4"),
    ),
    "__Z30mapAppleUpperAuthToBcomWpaAuthRjjbbj": (
        (0xC4, 0x7100203F, "WPA2 Personal Apple auth value 0x8"),
        (0x10C, 0x52801009, "WPA2 Personal firmware auth value 0x80"),
        (0x34, 0x7140043F, "WPA3 Personal Apple auth value 0x1000"),
        (0x11C, 0x52A00089, "WPA3 Personal firmware auth value 0x40000"),
    ),
    "__ZN23AppleBCMWLANScanAdapter18processScanResultsEPvmjyj": (
        (0x1D4, 0x91011104, "beacon header size 0x44"),
        (0x1D8, 0x52801922, "beacon event 0xc9"),
    ),
    "__ZN23AppleBCMWLANScanAdapter17eventScanCompleteEP14wl_event_msg_t": (
        (0x138, 0x52801DA2, "scan completion event 0xed"),
        (0x13C, 0x52800084, "scan completion size 4"),
    ),
    "__ZL13setCIPHER_KEYP17IO80211ControllerP23IO80211SkywalkInterfaceP20IO80211APIUserClientP13apple80211req": (
        (0x50, 0x7102511F, "CIPHER_KEY input size 0x94"),
        (0x100, 0x52800062, "CIPHER_KEY selector 3"),
    ),
    "__Z20mapAppleKeyToBcomKeyR11wl_wsec_keyPK14apple80211_key": (
        (0x6C, 0x79401C36, "CIPHER_KEY index at 0xe"),
        (0x70, 0x2940A428, "CIPHER_KEY length and cipher at 0x4 and 0x8"),
        (0xB4, 0x91004281, "CIPHER_KEY bytes at 0x10"),
        (0xDC, 0x79401A8A, "CIPHER_KEY flags at 0xc"),
        (0xFC, 0x91017280, "CIPHER_KEY peer at 0x5c"),
    ),
    "__ZN21IO80211InfraInterface21handleSupplicantEventEPvm": (
        (0x08, 0xF100A05F, "native supplicant event size 0x28"),
        (0x30, 0x1400167A, "native supplicant event calls handleKeyDone"),
    ),
    "__ZN26IOSkywalkEthernetInterface20initRegistrationInfoEPNS_16RegistrationInfoEjm": (
        (0x20, 0x52802608, "Skywalk Ethernet RegistrationInfo size 0x130"),
    ),
    "__ZN26IOSkywalkEthernetInterface20copyRegistrationInfoEPKNS_16RegistrationInfoE": (
        (0x94, 0x91042102, "Skywalk registration MAC at 0x108"),
    ),
    "__ZNK15IOSkywalkPacket16getPacketBuffersEPP21IOSkywalkPacketBufferj": (
        (0x1C, 0x1A893040, "Skywalk buffer view returns the smaller buffer count"),
    ),
    "__ZN26IOSkywalkRxCompletionQueue14enqueuePacketsEPKP15IOSkywalkPacketjj": (
        (0x80, 0x97FF6E84, "Skywalk RX completes via the networking helper"),
        (0x98, 0x52800014, "Skywalk RX returns success after transferring ownership"),
    ),
    "__ZN26IOSkywalkTxCompletionQueue15completePacketsEPP15IOSkywalkPacketj": (
        (0xB0, 0x52800022, "Skywalk TX completion marks the TX lane"),
        (0xFC, 0xD2802D11, "Skywalk TX returns packets through their pool"),
    ),
}

KERNEL_BINDINGS = {
    "kpi_IO80211Controller_postMessage": "__ZN17IO80211Controller11postMessageEP23IO80211SkywalkInterfacejPvmb",
    "kpi_SkywalkPool_allocatePacket": "__ZN25IOSkywalkPacketBufferPool14allocatePacketEPP15IOSkywalkPacketj",
    "kpi_SkywalkPool_deallocatePacket": "__ZN25IOSkywalkPacketBufferPool16deallocatePacketEP15IOSkywalkPacket",
    "kpi_SkywalkPacket_prepare": "__ZN15IOSkywalkPacket7prepareEP20IOSkywalkPacketQueueyj",
    "kpi_SkywalkPacket_getPacketBuffers": "__ZNK15IOSkywalkPacket16getPacketBuffersEPP21IOSkywalkPacketBufferj",
    "kpi_SkywalkPacket_getPacketBufferCount": "__ZNK15IOSkywalkPacket20getPacketBufferCountEv",
    "kpi_SkywalkPacket_setDataOffsetAndLength": "__ZN15IOSkywalkPacket22setDataOffsetAndLengthEtj",
    "kpi_SkywalkNetworkPacket_setLinkHeaderLength": "__ZN22IOSkywalkNetworkPacket19setLinkHeaderLengthEh",
    "kpi_SkywalkBuffer_getBufferSize": "__ZNK21IOSkywalkPacketBuffer13getBufferSizeEv",
    "kpi_SkywalkBuffer_getDataLength": "__ZNK21IOSkywalkPacketBuffer13getDataLengthEv",
    "kpi_SkywalkBuffer_getDataOffset": "__ZNK21IOSkywalkPacketBuffer13getDataOffsetEv",
    "kpi_SkywalkBuffer_getMemorySegment": "__ZNK21IOSkywalkPacketBuffer16getMemorySegmentEv",
    "kpi_SkywalkBuffer_getMemorySegmentOffset": "__ZNK21IOSkywalkPacketBuffer22getMemorySegmentOffsetEv",
    "kpi_SkywalkMemorySegment_getVirtualAddress": "__ZNK22IOSkywalkMemorySegment17getVirtualAddressEv",
    "kpi_SkywalkRxQueue_enqueuePackets": "__ZN26IOSkywalkRxCompletionQueue14enqueuePacketsEPKP15IOSkywalkPacketjj",
    "kpi_SkywalkTxQueue_enqueuePackets": "__ZN26IOSkywalkTxCompletionQueue14enqueuePacketsEPKP15IOSkywalkPacketjj",
    "kpi_SkywalkTxQueue_completePackets": "__ZN26IOSkywalkTxCompletionQueue15completePacketsEPP15IOSkywalkPacketj",
}


def verify(kernelcache: Path, linker_output: Path) -> None:
    raw = kernelcache.read_bytes()
    magic, cpu, _, kind = struct.unpack_from("<4I", raw)
    if (magic, cpu, kind) != (0xFEEDFACF, 0x0100000C, 0xC):
        raise ValueError("use a 64-bit ARM Mach-O fileset")
    segments = segments_of(raw)
    symbols, _ = load_symbols(kernelcache)
    for symbol, probes in PROBES.items():
        for offset, expected, description in probes:
            file_offset = file_offset_for(segments, symbols[symbol] + offset)
            if file_offset is None or struct.unpack_from("<I", raw, file_offset)[0] != expected:
                raise ValueError(f"{description} changed at {symbol} + {offset:#x}")
            print(f"{description} verified at {symbols[symbol] + offset:#018x}")

    lines = []
    for binding, symbol in KERNEL_BINDINGS.items():
        address = symbols[symbol]
        if file_offset_for(segments, address) is None:
            raise ValueError(f"{symbol} has no file mapping")
        lines.append(f"PROVIDE({binding} = {address:#018x});")
    linker_output.write_text("\n".join(lines) + "\n")
    print("PASS: verified the 26B131 WCL layouts and integration points and generated WCL bindings")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernelcache", type=Path)
    parser.add_argument("linker_output", type=Path)
    args = parser.parse_args()
    try:
        verify(args.kernelcache, args.linker_output)
    except (ValueError, KeyError, struct.error) as error:
        raise SystemExit(f"WCL ABI check failed: {error}") from error
