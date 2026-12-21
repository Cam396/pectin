"""Build the EL1 support object and bind it to a fresh 26B131 image.

Existing platform integration derived from Cam396. See ACKNOWLEDGMENTS.md.
"""
from __future__ import annotations

from dataclasses import dataclass
import struct
import subprocess
from pathlib import Path

SRC = Path(__file__).resolve().parent

VIRT_BASE = 0xFFFFFE0007004000
SHIM_VA = 0xFFFFFE0008D80000
SHIM_REGION = 0x8000  # 32 KiB inside FairPlayIOKit dead cipher body; pi5 kext RX starts right after
HOOK_VA = 0xFFFFFE000A0A450C  # sleh_synchronous, ESR_EC == 0 callout (10 instruction slots)
RET_OK_VA = 0xFFFFFE000A0A4C7C
FALL_VA = 0xFFFFFE000A0A4534


@dataclass(frozen=True)
class InterruptSite:
    address: int
    original: int
    handler: str
    call: bool = False


FIQ = InterruptSite(0xFFFFFE000A7F7B24, 0xD53800A8, "platform_fiq")
IRQ = InterruptSite(0xFFFFFE000A0A7E38, 0xD0005EA8, "platform_irq")


def interrupt_sites(symbols):
    # The 26B131 shared and banked loops issue stores without the mapped
    # register base. Preserve each method's initial BTI and replace the loop.
    def interface(method, expected, handler):
        name = f"__ZN13AppleARMGICv2{len(method)}{method}Ev"
        if name not in symbols:
            raise ValueError(f"Missing AppleARMGICv2::{method} in 26B131")
        return InterruptSite(symbols[name] + 4, expected, handler)

    return (
        FIQ, IRQ,
        InterruptSite(0xFFFFFE000A0A81B0, 0xD538C814, "platform_ack", call=True),
        InterruptSite(0xFFFFFE000A0A81D0, 0xD518C834, "platform_finish", call=True),
        interface("initSharedInterface", 0xB940A808, "gic_configure_shared"),
        interface("initBankedInterface", 0x52808008, "gic_configure_banked"),
    )


def off(va: int) -> int:
    return va - VIRT_BASE


def rd32(kc: bytearray, va: int) -> int:
    return struct.unpack_from("<I", kc, off(va))[0]


def wr32(kc: bytearray, va: int, insn: int) -> None:
    struct.pack_into("<I", kc, off(va), insn)


def branch(source, destination, *, link=False):
    delta = destination - source
    if (source | destination) & 3 or not -(1 << 27) <= delta < (1 << 27):
        raise ValueError(f"Invalid A64 branch from {source:#x} to {destination:#x}")
    return (0x94000000 if link else 0x14000000) | ((delta // 4) & 0x3ffffff)


@dataclass(frozen=True)
class Platform:
    body: bytes
    dispatch: bytes
    symbols: dict[str, int]
    sites: tuple[InterruptSite, ...]

    @property
    def cache_start(self):
        return SHIM_VA + len(self.body)

    def verify(self, image):
        start = off(SHIM_VA)
        if image[start:start + len(self.body)] != self.body:
            raise ValueError("The driver build changed the linked platform")
        if image[off(HOOK_VA):off(FALL_VA)] != self.dispatch:
            raise ValueError("The driver build changed exception dispatch")
        for address, instruction in self.routes():
            if rd32(image, address) != instruction:
                raise ValueError(f"Interrupt route changed at {address:#x}")

    def routes(self):
        for site in self.sites:
            yield site.address, branch(site.address, self.symbols[site.handler], link=site.call)

    def bind(self, image):
        check_fresh(image, self.sites)
        start = off(SHIM_VA)
        if len(self.dispatch) != FALL_VA - HOOK_VA:
            raise ValueError("Invalid dispatch size")
        room = SHIM_REGION - len(self.body)
        if not self.body or len(self.body) % 64 or room < 0 or start + SHIM_REGION > len(image):
            raise ValueError("Invalid EL1 support extent")
        image[start:start+SHIM_REGION] = self.body + struct.pack("<I", 0xd503201f) * (room // 4)
        for address, instruction in self.routes():
            wr32(image, address, instruction)
        image[off(HOOK_VA):off(FALL_VA)] = self.dispatch
        one_time_patches(image)
        self.verify(image)


def link(work: Path, sites: tuple[InterruptSite, ...]) -> Platform:
    """Let the target linker own code layout, interrupt continuations and padding."""
    definitions = dict(platform_base=SHIM_VA, platform_size=SHIM_REGION,
                       fault_site=HOOK_VA, resume_user=RET_OK_VA, dispatch_fault=FALL_VA,
                       fiq_resume=FIQ.address + 4, fiq_done=0xfffffe000a7f7c88,
                       irq_dispatch=IRQ.address + 8, irq_done=0xfffffe000a0a7e64)
    program = work / "platform.elf"
    binary = program.with_suffix(".bin")
    subprocess.run(["aarch64-elf-gcc", "-mcpu=cortex-a76", "-O2", "-Wall", "-Wextra",
                    "-mgeneral-regs-only", "-ffreestanding", "-nostdlib", "-fno-pic",
                    "-fno-stack-protector", "-static", "-no-pie", "-Wl,--build-id=none",
                    *[f"-Wl,--defsym={key}={value:#x}" for key, value in definitions.items()],
                    "-T", SRC / "platform.ld", SRC / "el1_shim.c",
                    SRC / "controller.c", SRC / "interrupts.S",
                    "-o", program], check=True)
    names = subprocess.check_output(["aarch64-elf-nm", "--defined-only", "--extern-only",
                                     "--format=posix", program], text=True)
    symbols = {key: int(address, 16) for key, kind, address, *_ in
               (line.split() for line in names.splitlines()) if kind == "T"}
    subprocess.run(["aarch64-elf-objcopy", "-O", "binary", "-j", ".support",
                    program, binary], check=True)
    dispatch = program.with_suffix(".dispatch")
    subprocess.run(["aarch64-elf-objcopy", "-O", "binary", "-j", ".dispatch",
                    program, dispatch], check=True)
    return Platform(binary.read_bytes(), dispatch.read_bytes(), symbols, sites)


def check_fresh(image, sites):
    if len({site.address for site in sites}) != len(sites):
        raise ValueError("Overlapping interrupt sites")
    for site in sites:
        offset = off(site.address)
        if offset < 0 or offset + 4 > len(image) or offset % 4:
            raise ValueError(f"Invalid instruction location for {site.handler}")
        if rd32(image, site.address) != site.original:
            raise ValueError(f"Unexpected instruction for {site.handler} at {site.address:#x}")


def one_time_patches(kc: bytearray) -> None:
    """Boot patches applied once to a fresh kernelcache (not shim relocation)."""
    def patch(va: int, expect: int, new_words: tuple[int, ...]) -> None:
        got = rd32(kc, va)
        if got != expect:
            raise RuntimeError(f"unexpected instruction at {va:#x}: {got:#010x} != {expect:#010x}")
        struct.pack_into(f"<{len(new_words)}I", kc, off(va), *new_words)

    # Deferred IPIs on AppleARMGICv2: cbnz w2, panic -> nop (immediate SGI #1); cancelDeferredIPI -> ret
    patch(0xFFFFFE0007FB0574, 0x35000242, (0xD503201F,))
    wr32(kc, 0xFFFFFE0007FB1408, 0xD65F03C0)
    # Standard ARM GICv2m MSI_TYPER (bit 31 clear) accepted by AppleVirtualPlatformPCIEMSIController
    patch(0xFFFFFE0008AACA64, 0x36F80468, (0xD503201F,))
    # IOPCIDevice::extendedFindPCICapability: always walk the real capability list
    patch(0xFFFFFE000952D1B8, 0xB40002C9, (0x14000016,))
    # SECURITY: SIP off (csr_active_config = 0x1fff), sealed-root hash authentication off, and the
    # mandatory sealed root snapshot lookup skipped. These remove integrity guarantees of a stock boot.
    struct.pack_into("<I", kc, off(0xFFFFFE000794A3F8), 0x1FFF)
    patch(0xFFFFFE0009BCC3EC, 0xD503237F, (0x52800000, 0xD65F03C0))
    patch(0xFFFFFE0009BD431C, 0x360016C0, (0xD503201F,))
    # __darwin_trap_ignition_get_blob: return ENOENT instead of waiting forever for an AVP/SEP blob
    patch(0xFFFFFE000844C74C, 0xD503237F, (0x52800040, 0xD65F03C0))
    # SECURITY: cs_validate_page accepts pages the shim rewrote in place (it would otherwise mark them
    # tainted and fail with EBADMACHO). This also hides any other modification of those pages.
    patch(0xFFFFFE000A52FE20, 0x340003C0, (0x1400001E,))
    # waitQuiet timeouts shortened (di_root_ramfile_init -1 -> ~1 s, post-mountroot 30 s -> ~1 s)
    patch(0xFFFFFE000A7BD7C0, 0x92800001, (0xD2A80001,))
    patch(0xFFFFFE000A7E811C, 0xD2958001, (0xD2A80001, 0xD503201F, 0xD503201F))
    # Skip blocking SecureRootName/xART callback and ARV rootvp check (ephemeral RestoreRamDisk)
    patch(0xFFFFFE000A474EDC, 0x940D1D9F, (0xD503201F,))
    patch(0xFFFFFE000A475128, 0x35004168, (0xD503201F,))
    # Translated (Rosetta 2) threads' IMPDEF accesses on EL0 entry and exit, done inline
    for va, expect, new in TRANSLATED_IMPDEF_SITES:
        patch(va, expect, (new,))


def _sysreg_x0(is_read: int, op1: int, crn: int, crm: int, op2: int) -> int:
    """MRS x0, S3_<op1>_C<crn>_C<crm>_<op2> (is_read=1) or MSR S3_..., x0 (is_read=0)."""
    return 0xD5100000 | (is_read << 21) | (1 << 19) | (op1 << 16) | (crn << 12) | (crm << 8) | (op2 << 5)


# For a thread with the translated flag set, each of the four EL0 exception vectors reads two Apple
# IMPDEF registers, S3_6_C15_C8_3 and S3_6_C15_C2_5, and the return to EL0 writes them back. The A76
# has neither, so with HCR_EL2.TIDCP every access traps to EL2, which reads 0 and ignores the write:
# four EL2 round trips per syscall, fault or shim trap of an x86_64 process. Do the same inline:
# MRS -> MOV x0, #0 and MSR -> NOP. Native threads never take these paths. From Project Malum d81aa87a.
_TRANSLATED_VECTORS = (0xFFFFFE0009ECDB54, 0xFFFFFE0009ECDD94, 0xFFFFFE0009ECDFD8, 0xFFFFFE0009ECE21C)
TRANSLATED_IMPDEF_SITES = tuple(
    [(va, _sysreg_x0(1, 6, 15, 8, 3), 0xD2800000) for va in _TRANSLATED_VECTORS]
    + [(va + 0xC, _sysreg_x0(1, 6, 15, 2, 5), 0xD2800000) for va in _TRANSLATED_VECTORS]
    + [(0xFFFFFE0009ECE94C, _sysreg_x0(0, 6, 15, 8, 3), 0xD503201F),
       (0xFFFFFE0009ECE954, _sysreg_x0(0, 6, 15, 2, 5), 0xD503201F)]
)
