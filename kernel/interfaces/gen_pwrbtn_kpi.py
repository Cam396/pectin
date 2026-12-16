#!/usr/bin/env python3
"""kernelcache bindings for pwrbtn_bcm2712.cpp (PectinPi5PowerButton, an IOHIDEventService).

Writes <build>/pwrbtn_kpi_addrs.ld and <build>/pwrbtn_kpi_slots.hpp. Called by kernel/interfaces/build.py.

The overridden vtable slots are the ones the stock AppleVirtualPlatformButtons (the 26B131 power-key
service in com.apple.driver.AppleVirtualPlatform) overrides. Each slot is resolved twice and must
agree: once from the IOHIDEventService base vtable, once from the AppleVirtualPlatformButtons vtable.
Any mismatch fails the build.
"""

from __future__ import annotations

import importlib.util
from pathlib import Path

SYMS = [
    ("kpi_pwrbtn_vtable_IOHIDEventService", "__ZTV17IOHIDEventService"),
    ("kpi_pwrbtn_gMetaClass_IOHIDEventService", "__ZN17IOHIDEventService10gMetaClassE"),
    ("kpi_pwrbtn_IOHIDEventService_ctor", "__ZN17IOHIDEventServiceC2EPK11OSMetaClass"),
    ("kpi_pwrbtn_IOHIDEventService_init", "__ZN17IOHIDEventService4initEP12OSDictionary"),
    ("kpi_pwrbtn_IOHIDEventService_start", "__ZN17IOHIDEventService5startEP9IOService"),
    ("kpi_pwrbtn_IOHIDEventService_handleStart", "__ZN17IOHIDEventService11handleStartEP9IOService"),
    ("kpi_pwrbtn_IOHIDEventService_dispatchEvent", "__ZN17IOHIDEventService13dispatchEventEP10IOHIDEventj"),
    ("kpi_pwrbtn_IOHIDEvent_keyboardEvent", "__ZN10IOHIDEvent13keyboardEventEyjjbj"),
    ("kpi_pwrbtn_IOHIDEvent_temperatureEvent", "__ZN10IOHIDEvent16temperatureEventEyij"),
    ("kpi_pwrbtn_IOHIDEvent_getIntegerValue", "__ZN10IOHIDEvent15getIntegerValueEjj"),
    ("kpi_pwrbtn_IOWorkLoop_workLoop", "__ZN10IOWorkLoop8workLoopEv"),
]

# (constant, base-class method in the IOHIDEventService vtable, AppleVirtualPlatformButtons override)
SLOTS = [
    ("kSlotPwrHandleStart", "__ZN17IOHIDEventService11handleStartEP9IOService",
     "__ZN27AppleVirtualPlatformButtons11handleStartEP9IOService"),
    ("kSlotPwrGetPrimaryUsagePage", "__ZN17IOHIDEventService19getPrimaryUsagePageEv",
     "__ZN27AppleVirtualPlatformButtons19getPrimaryUsagePageEv"),
    ("kSlotPwrGetPrimaryUsage", "__ZN17IOHIDEventService15getPrimaryUsageEv",
     "__ZN27AppleVirtualPlatformButtons15getPrimaryUsageEv"),
    ("kSlotPwrCopyEvent", "__ZN17IOHIDEventService9copyEventEjP10IOHIDEventj",
     "__ZN27AppleVirtualPlatformButtons9copyEventEjP10IOHIDEventj"),
    ("kSlotPwrGetWorkLoop", "__ZNK9IOService11getWorkLoopEv",
     "__ZNK27AppleVirtualPlatformButtons11getWorkLoopEv"),
]
# Synthetic values = what the real 26B131 resolution gives (ipsw kernel cpp --methods).
SYNTHETIC_SLOTS = {"kVtableSlotsIOHIDEventService": 326, "kSlotPwrHandleStart": 272,
                   "kSlotPwrGetPrimaryUsagePage": 303, "kSlotPwrGetPrimaryUsage": 304, "kSlotPwrCopyEvent": 305,
                   "kSlotPwrGetWorkLoop": 215}


def _load_gen_kpi(here: Path):
    spec = importlib.util.spec_from_file_location("bindings", here / "bindings.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def resolve(here: Path, kc_ref: Path, synthetic: bool) -> tuple[dict[str, int], dict[str, int]]:
    if synthetic:
        addrs = {k: 0xfffffe0007400000 + i * 0x100 for i, (k, _) in enumerate(SYMS)}
        return addrs, dict(SYNTHETIC_SLOTS)
    gk = _load_gen_kpi(here)
    syms, _addr2sym = gk.load_symbols(kc_ref)
    raw = kc_ref.read_bytes()
    need = [n for _, n in SYMS] + [n for _, a, b in SLOTS for n in (a, b)] + ["__ZTV27AppleVirtualPlatformButtons"]
    missing = [n for n in need if n not in syms]
    if missing:
        raise SystemExit(f"ERROR: pwrbtn: symbols missing from {kc_ref}: {missing}")
    addrs = {k: syms[n] for k, n in SYMS}
    vt_base = gk.vtable_slots(raw, syms["__ZTV17IOHIDEventService"])
    vt_avpb = gk.vtable_slots(raw, syms["__ZTV27AppleVirtualPlatformButtons"])
    if len(vt_base) != len(vt_avpb):
        raise SystemExit(f"ERROR: pwrbtn: IOHIDEventService has {len(vt_base)} slots, "
                         f"AppleVirtualPlatformButtons {len(vt_avpb)}")
    slots = {"kVtableSlotsIOHIDEventService": len(vt_base)}
    for const, base_name, avpb_name in SLOTS:
        ib = [i for i, v in enumerate(vt_base) if v == syms[base_name]]
        ia = [i for i, v in enumerate(vt_avpb) if v == syms[avpb_name]]
        if len(ia) != 1 or ia[0] not in ib:
            raise SystemExit(f"ERROR: pwrbtn vtable: {avpb_name} at {ia}, base {base_name} at {ib}")
        slots[const] = ia[0]
    # The slots we take over by number must be the standard OSObject ones in this vtable too.
    for idx, name in ((0, "__ZN17IOHIDEventServiceD1Ev"), (1, "__ZN17IOHIDEventServiceD0Ev"),
                      (7, "__ZNK17IOHIDEventService12getMetaClassEv")):
        if name in syms and vt_base[idx] != syms[name]:
            raise SystemExit(f"ERROR: pwrbtn vtable: slot {idx} is not {name}")
    print("[pectin:kext] pwrbtn: IOHIDEventService vtable " + ", ".join(f"{k}={v}" for k, v in slots.items())
          + " (cross-checked against AppleVirtualPlatformButtons)")
    return addrs, slots


def generate(here: Path, build: Path, kc_ref: Path, synthetic: bool) -> None:
    addrs, slots = resolve(here, kc_ref, synthetic)
    (build / "pwrbtn_kpi_addrs.ld").write_text("".join(f"{k} = {v:#x};\n" for k, v in addrs.items()))
    (build / "pwrbtn_kpi_slots.hpp").write_text(
        "#pragma once\n/* Auto-generated by gen_pwrbtn_kpi.py -- DO NOT EDIT */\n"
        "#include <stdint.h>\n\nnamespace pectin::kpi {\n"
        + "".join(f"inline constexpr uint32_t {k} = {v}u;\n" for k, v in slots.items())
        + "}  // namespace pectin::kpi\n")
