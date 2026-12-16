#!/usr/bin/env python3
"""Verify the native station ABI against the target's translated ARM64 fileset."""

import argparse
import hashlib
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "kernel/interfaces"))
from bindings import VIRT_BASE, load_symbols, vtable_slots


CONTROLLER = "__ZTV17IO80211Controller"
INFRA_PROTOCOL = "__ZTV20IO80211InfraProtocol"
BROADCOM_CONTROLLER = "__ZTV16AppleBCMWLANCore"
BROADCOM_INFRA = "__ZTV25AppleBCMWLANInfraProtocol"
BROADCOM_STATION = "__ZTV28AppleBCMWLANSkywalkInterface"
PURE_VIRTUAL = "___cxa_pure_virtual"

REQUIRED_VTABLES = {
    CONTROLLER: {
        190: "__ZN17IO80211Controller5startEP9IOService",
        191: "__ZN17IO80211Controller4stopEP9IOService",
        401: "__ZN17IO80211Controller15createWorkQueueEv",
        409: PURE_VIRTUAL,
        447: "__ZN17IO80211Controller15attachInterfaceEP8OSObjectP9IOService",
    },
    INFRA_PROTOCOL: {
        190: "__ZN21IO80211InfraInterface5startEP9IOService",
        191: "__ZN21IO80211InfraInterface4stopEP9IOService",
        244: "__ZN23IO80211SkywalkInterface13newUserClientEP4taskPvjP12OSDictionaryPP12IOUserClient",
        385: "__ZN23IO80211SkywalkInterface13getControllerEv",
        475: "__ZN21IO80211InfraInterface12setLinkStateE16IO80211LinkStatejbjj",
        476: "__ZN21IO80211InfraInterface20setLinkStateInternalE16IO80211LinkStatejbjj",
        489: PURE_VIRTUAL,
        562: PURE_VIRTUAL,
    },
}

REQUIRED_HANDLERS = {
    "__ZL24gInternalGetHandlerTable": {
        11: "__Z24apple80211getSCAN_RESULTP23IO80211SkywalkInterfaceP22apple80211_scan_result",
    },
    "__ZL24gInternalSetHandlerTable": {
        3: "__Z23apple80211setCIPHER_KEYP23IO80211SkywalkInterfaceP14apple80211_key",
        10: "__Z21apple80211setSCAN_REQP23IO80211SkywalkInterfaceP20apple80211_scan_data",
        20: "__Z22apple80211setASSOCIATEP23IO80211SkywalkInterfaceP21apple80211_assoc_data",
        425: "__Z30apple80211setWCL_LEAVE_NETWORKP23IO80211SkywalkInterfaceP24apple80211_leave_network",
        438: "__Z27apple80211setWCL_JOIN_ABORTP23IO80211SkywalkInterfaceP25apple80211_wcl_abort_join",
        441: "__Z25apple80211setWCL_SCAN_REQP23IO80211SkywalkInterfaceP21apple80211ScanRequest",
        442: "__Z26apple80211setWCL_ASSOCIATEP23IO80211SkywalkInterfaceP25apple80211AssocCandidates",
        454: "__Z34apple80211setWCL_LINK_STATE_UPDATEP23IO80211SkywalkInterfaceP32apple80211_wcl_update_link_state",
    },
}

REQUIRED_SYMBOLS = (
    "__ZN17IO80211ControllerC2EPK11OSMetaClass",
    "__ZN20IO80211InfraProtocolC2EPK11OSMetaClass",
    "__ZN21IO80211InfraInterface30registerInfraEthernetInterface"
    "EPN26IOSkywalkEthernetInterface16RegistrationInfoEPP20IOSkywalkPacketQueuejP25IOSkywalkPacketBufferPoolS7_",
    "__ZN21IO80211InfraInterface21handleSupplicantEventEPvm",
    "__ZN21IO80211InfraInterface13handleKeyDoneEbb",
    "__ZN11IO80211Glue11withOptionsEP23IO80211SkywalkInterface",
    "__ZN11IO80211Glue13sendIOUCToWclEjjPvmRb",
    "__ZN11IO80211Glue15routeEventToWclEjPvm",
    "__ZN7WCLGlue19sendMessageToDriverER20bulletinBoardMessage",
    "__ZN25IOSkywalkPacketBufferPool8withNameEPKcP8OSObjectjPKNS_11PoolOptionsE",
)


def verify(kernelcache: Path) -> None:
    raw = kernelcache.read_bytes()
    symbols, names_by_address = load_symbols(kernelcache)
    magic, cpu, _, filetype = struct.unpack_from("<4I", raw)
    if (magic, cpu, filetype) != (0xFEEDFACF, 0x0100000C, 0xC):
        raise ValueError("use a 64-bit ARM Mach-O fileset")
    print(f"Kernelcache {kernelcache} SHA-256 {hashlib.sha256(raw).hexdigest()}")
    for symbol in REQUIRED_SYMBOLS:
        print(f"entry {symbols[symbol]:#018x} {symbol}")
    for vtable, expected_slots in REQUIRED_VTABLES.items():
        slots = vtable_slots(raw, symbols[vtable], max_slots=800)
        for index, name in expected_slots.items():
            if slots[index] != symbols[name]:
                raise ValueError(f"{vtable}[{index}] does not resolve to {name}")
            print(f"slot {vtable}[{index}] {slots[index]:#018x} {name}")
    for vtable, references, expected_count in (
        (CONTROLLER, (BROADCOM_CONTROLLER,), 12),
        (INFRA_PROTOCOL, (BROADCOM_INFRA, BROADCOM_STATION), 201),
    ):
        base = vtable_slots(raw, symbols[vtable], max_slots=800)
        reference_slots = [vtable_slots(raw, symbols[name], max_slots=800) for name in references]
        pure_slots = [i for i, pointer in enumerate(base) if pointer == symbols[PURE_VIRTUAL]]
        if len(pure_slots) != expected_count:
            raise ValueError(f"{vtable} has {len(pure_slots)} pure slots, expected {expected_count}")
        print(f"{vtable} has {len(base)} slots, {len(pure_slots)} pure")
        for index in pure_slots:
            for name, slots in zip(references, reference_slots):
                pointer = slots[index]
                names = names_by_address.get(pointer, ())
                print(f"reference {name}[{index}] {pointer:#018x} {' '.join(names)}")
    station = vtable_slots(raw, symbols[BROADCOM_STATION], max_slots=800)
    for index, name in (
        (489, "__ZN25AppleBCMWLANInfraProtocol7getRSSIEP20apple80211_rssi_data"),
        (562, "__ZN25AppleBCMWLANInfraProtocol13setCIPHER_KEYEP14apple80211_key"),
    ):
        if station[index] != symbols[name]:
            raise ValueError(f"{BROADCOM_STATION}[{index}] does not resolve to {name}")
    for table, expected_handlers in REQUIRED_HANDLERS.items():
        for selector, name in expected_handlers.items():
            address = symbols[table] + (selector - 1) * 8
            pointer, = struct.unpack_from("<Q", raw, address - VIRT_BASE)
            if pointer and pointer < 0xFFFFFE0000000000:
                # Same DYLD_CHAINED_PTR_64_KERNEL_CACHE encoding as the KPI vtables.
                pointer = VIRT_BASE + (pointer & 0x3FFFFFFF)
            if pointer != symbols[name]:
                raise ValueError(f"{table} selector {selector} does not resolve to {name}")
            print(f"request {table} {selector} {pointer:#018x} {name}")
    print("PASS: native station symbols, vtable slots and WCL handler selectors")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernelcache", type=Path)
    try:
        verify(parser.parse_args().kernelcache)
    except (ValueError, KeyError, IndexError, struct.error) as error:
        raise SystemExit(f"Native Wi-Fi ABI check failed: {error}") from error
