"""Post-link platform adaptations for the 26B131 driver image.

The earlier compatibility policies remain release-specific. See ACKNOWLEDGMENTS.md.
"""
import struct
import subprocess
import tempfile
from pathlib import Path

from translation.el1 import SHIM_REGION, SHIM_VA, branch, off as va_to_fo
from image import output_file

VA_AVP_LATE_INIT_PATCH    = 0xFFFFFE00089A86A8
VA_AVP_LATE_INIT_EPILOGUE = 0xFFFFFE00089A878C
VA_HW_CRYPT               = 0xFFFFFE00089A88E0
SZ_HW_CRYPT               = 0x1E0
VA_AES_ENC_KEY256         = 0xFFFFFE000A6B6C30
VA_AES_DEC_KEY256         = 0xFFFFFE000A6B6CC4
VA_AES_ENC_CBC            = 0xFFFFFE000A6B6850
VA_AES_DEC_CBC            = 0xFFFFFE000A6B69F0

# Fix 42: Cortex-A76 non-coherent cache maintenance & NC/WC PTE coherency (26B131 vma2)
VA_VM_FIRST_PHYS          = 0xFFFFFE0007930150
VA_VM_LAST_PHYS           = 0xFFFFFE0007930158
VA_PTOV_TABLE             = 0xFFFFFE00078A5110
VA_REAL_PHYS_SIZE         = 0xFFFFFE00078A51D0
VA_GPHYS_BASE             = 0xFFFFFE000796D210
VA_GVIRT_BASE             = 0xFFFFFE0007969508

VA_CLEANPOC_INTERNAL      = 0xFFFFFE0009ECD56C
VA_CLEANPOC_NOBARRIER     = 0xFFFFFE0009ECD5B8
VA_WIMG_TO_PTE            = 0xFFFFFE000A082488
VA_PMAP_SET_CACHE_ATTR    = 0xFFFFFE000A0924DC
VA_PMAP_BATCH_CACHE_ATTR  = 0xFFFFFE000A0925A8
VA_BZERO_PHYS_POST_A      = 0xFFFFFE000A0A3600
VA_BZERO_PHYS_POST_B      = 0xFFFFFE000A0A3640
VA_BZERO_PHYS_NEXT        = 0xFFFFFE000A0A3294
VA_BZERO_PHYS_UNMAP       = 0xFFFFFE000A0A3604


def find_fileset_symbol(buf: bytes | bytearray, bundle_id: bytes, sym_name: bytes) -> int | None:
    ncmds = struct.unpack_from("<I", buf, 16)[0]
    off = 32
    for _ in range(ncmds):
        cmd, cmdsz = struct.unpack_from("<II", buf, off)
        if cmd == 0x80000035:  # LC_FILESET_ENTRY
            _, foff, str_off = struct.unpack_from("<QQI", buf, off + 8)
            end = buf.find(b"\x00", off + str_off, off + cmdsz)
            if bytes(buf[off + str_off : end]) == bundle_id:
                kncmds = struct.unpack_from("<I", buf, foff + 16)[0]
                koff = foff + 32
                for _ in range(kncmds):
                    kcmd, ksz = struct.unpack_from("<II", buf, koff)
                    if kcmd == 0x2:  # LC_SYMTAB
                        symoff, nsyms, stroff, strsize = struct.unpack_from("<IIII", buf, koff + 8)
                        needle = sym_name + b"\x00"
                        pos = buf.find(needle, stroff, stroff + strsize)
                        if pos >= 0:
                            strx = pos - stroff
                            for i in range(nsyms):
                                if struct.unpack_from("<I", buf, symoff + i * 16)[0] == strx:
                                    return struct.unpack_from("<Q", buf, symoff + i * 16 + 8)[0]
                    koff += ksz
        off += cmdsz
    return None


ASM_HW_CRYPT = r"""
.text
.global _hw_crypt
_hw_crypt:
    bti     c
    pacibsp
    tst     w4, #0xf
    b.eq    1f
    mov     w0, #0
    ret
1:
    cbnz    w4, 2f
    mov     w0, #1
    ret
2:
    sub     sp, sp, #0x180
    stp     x21, x22, [sp, #0x150]
    stp     x19, x20, [sp, #0x160]
    stp     x29, x30, [sp, #0x170]
    add     x29, sp, #0x170

    mov     w19, w0
    cmp     w19, #0
    csel    x20, x2, x3, ne
    csel    x21, x3, x2, ne
    lsr     w22, w4, #4

    stp     xzr, xzr, [sp, #0x140]
    cbz     x1, 3f
    ldp     x8, x9, [x1]
    stp     x8, x9, [sp, #0x140]
3:
    adr     x0, uid_key
    mov     x1, sp
    cbz     w19, do_decrypt

do_encrypt:
    bl      aes_enc_key
    mov     x0, x20
    add     x1, sp, #0x140
    mov     w2, w22
    mov     x3, x21
    mov     x4, sp
    bl      aes_enc_cbc
    b       done

do_decrypt:
    bl      aes_dec_key
    mov     x0, x20
    add     x1, sp, #0x140
    mov     w2, w22
    mov     x3, x21
    mov     x4, sp
    bl      aes_dec_cbc

done:
    cmp     w0, #0
    cset    w0, eq

    ldp     x29, x30, [sp, #0x170]
    ldp     x19, x20, [sp, #0x160]
    ldp     x21, x22, [sp, #0x150]
    add     sp, sp, #0x180
    ret

    .balign 16
uid_key:
    .ascii  "RavynOS-Pi5-BCM2712-AKS-UID-Key!"
"""

ASM_COHERENCY_FIX = r"""
.text
.balign 4

/* 1. Dynamic CTR_EL0.DminLine CleanPoC_DcacheRegion_internal (replaces 128B loop
 *    at 0xfffffe0009ecd56c) & nobarrier variant (replaces 128B loop at 0x...5b8).
 *    ABI: x0 = va, x1 = length. Clobbers ONLY x0, x1, x2, x9, x10, x11.
 *    Handles length == 0 safely. Steps by 4 << CTR_EL0.DminLine (64B on A76). */
.global pectin_clean_poc_dcache_region
pectin_clean_poc_dcache_region:
    cbz     x1, 2f
    dsb     sy
    mrs     x9, CTR_EL0
    ubfx    x9, x9, #16, #4
    mov     x10, #4
    lsl     x10, x10, x9
    sub     x11, x10, #1
    add     x2, x0, x1
    bic     x0, x0, x11
1:
    dc      civac, x0
    add     x0, x0, x10
    cmp     x0, x2
    b.lo    1b
2:
    dsb     sy
    ret

.global pectin_clean_poc_dcache_region_nobarrier
pectin_clean_poc_dcache_region_nobarrier:
    cbz     x1, 2f
    mrs     x9, CTR_EL0
    ubfx    x9, x9, #16, #4
    mov     x10, #4
    lsl     x10, x10, x9
    sub     x11, x10, #1
    add     x2, x0, x1
    bic     x0, x0, x11
1:
    dc      civac, x0
    add     x0, x0, x10
    cmp     x0, x2
    b.lo    1b
2:
    ret

/* 2. Hook for _wimg_to_pte(unsigned int wimg [x0], pmap_paddr_t pa [x1]).
 *    Fast path (WB/DEFAULT/INNERWBACK): 2 insns, zero memory traffic.
 *    Non-WB path (WCOMB/IO/WTHRU/RT/POSTED*): cleans+invalidates the 16 KiB
 *    managed DRAM page via its physmap alias to PoC before PTE creation.
 *    Pure leaf: preserves x0..x8 (with x8 = original x0), x17..x30, sp. */
.global pectin_wimg_to_pte_hook
pectin_wimg_to_pte_hook:
    mov     x8, x0
    tst     w8, #0xc
    b.ne    1f
    b       va_wimg_to_pte_resume
1:
    bic     x9, x1, #0x3fff
    mov     x14, #0x4000
    adr     x16, 2f
    b       pectin_clean_managed_pa_range_x16
2:
    b       va_wimg_to_pte_resume

/* 3. Hook for _bzero_phys_internal post-zeroing (replaces cbz w25, next_chunk
 *    at 0xfffffe000a0a3600 and 0xfffffe000a0a3640).
 *    Fast path (WB page): cbnz w25; tst w22, #0xc; b.eq next_chunk.
 *    Non-WB page zeroed via cacheable physmap: cleans+invalidates [kva, kva+count)
 *    to PoC at CTR_EL0.DminLine stride. Pure leaf: preserves x19..x30, sp. */
.global pectin_bzero_phys_post
pectin_bzero_phys_post:
    cbnz    w25, 1f
    tst     w22, #0xc
    b.eq    2f
    mov     x9, x20
    ldr     x14, [sp, #0x28]
    adr     x16, 2f
    b       pectin_clean_managed_pa_range_x16
1:
    b       va_bzero_phys_unmap
2:
    b       va_bzero_phys_next

/* Shared pure-leaf helper:
 *   In:  x9 = PA, x14 = byte length, x16 = return PC
 *   Preserves x0..x8, x17..x30, sp. Clobbers x9..x15.
 *   Guards: len != 0, vm_first_phys <= pa < vm_last_phys (skips MMIO & early boot),
 *   ptov_table[0..7] then (pa - gPhysBase) < real_phys_size && gVirtBase != 0. */
pectin_clean_managed_pa_range_x16:
    cbz     x14, .Lret_x16
    adrp    x10, va_vm_first_phys
    ldr     x11, [x10, #:lo12:va_vm_first_phys]
    adrp    x10, va_vm_last_phys
    ldr     x12, [x10, #:lo12:va_vm_last_phys]
    cmp     x9, x11
    ccmp    x9, x12, #2, hs
    b.hs    .Lret_x16

    adrp    x11, va_ptov_table
    add     x11, x11, #:lo12:va_ptov_table
    add     x12, x11, #0xc0
.Lptov_loop:
    ldr     x15, [x11, #0x10]
    cbz     x15, .Lptov_miss
    ldr     x13, [x11, #0x0]
    subs    x10, x9, x13
    ccmp    x10, x15, #2, hs
    b.lo    .Lptov_hit
    add     x11, x11, #0x18
    cmp     x11, x12
    b.lo    .Lptov_loop
    b       .Lptov_miss
.Lptov_hit:
    ldr     x13, [x11, #0x8]
    add     x10, x13, x10
    b       .Ldo_civac

.Lptov_miss:
    adrp    x11, va_gPhysBase
    ldr     x12, [x11, #:lo12:va_gPhysBase]
    adrp    x11, va_real_phys_size
    ldr     x15, [x11, #:lo12:va_real_phys_size]
    subs    x10, x9, x12
    ccmp    x10, x15, #2, hs
    b.hs    .Lret_x16
    adrp    x11, va_gVirtBase
    ldr     x12, [x11, #:lo12:va_gVirtBase]
    cbz     x12, .Lret_x16
    add     x10, x12, x10

.Ldo_civac:
    dsb     sy
    mrs     x11, CTR_EL0
    ubfx    x11, x11, #16, #4
    mov     x12, #4
    lsl     x12, x12, x11
    sub     x13, x12, #1
    add     x15, x10, x14
    bic     x10, x10, x13
.Lcivac_loop:
    dc      civac, x10
    add     x10, x10, x12
    cmp     x10, x15
    b.lo    .Lcivac_loop
    dsb     sy
.Lret_x16:
    br      x16
"""


def linked_text(assembly, architecture, address, capacity, **bindings):
    """Relocate exactly one block of instructions inside a fixed kernel allocation."""
    if capacity <= 0 or address % 4:
        raise ValueError("Invalid instruction allocation")
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        script = root / "allocation.ld"
        script.write_text(f"""
            MEMORY {{ code (rx) : ORIGIN = {address:#x}, LENGTH = {capacity:#x} }}
            SECTIONS {{
                .text : {{ *(.text .text.*) }} >code
                .extra : {{ *(.data* .bss* .rodata* .got* COMMON) }} >code
                /DISCARD/ : {{ *(.comment .note* .eh_frame*) }}
            }}
            ASSERT(!SIZEOF(.extra), "unexpected data allocation")
        """)
        subprocess.run(["clang", "--target=aarch64-none-elf", f"-march={architecture}",
                        "-c", "-x", "assembler", "-", "-o", "block.o"],
                       cwd=root, input=assembly, text=True, check=True)
        subprocess.run(["aarch64-elf-ld", "-T", script,
                        *(f"--defsym={key}={value:#x}" for key, value in bindings.items()),
                        "block.o", "-o", "block.elf"], cwd=root, check=True)
        subprocess.run(["aarch64-elf-objcopy", "-O", "binary", "-j", ".text",
                        "block.elf", "text"], cwd=root, check=True)
        text = (root / "text").read_bytes()
        listing = subprocess.check_output(["aarch64-elf-nm", "--extern-only", "--defined-only",
                                           "--format=posix", "block.elf"], cwd=root, text=True)
    symbols = {k: int(v, 16) for k, kind, v, *_ in map(str.split, listing.splitlines()) if kind == "T"}
    if not text or len(text) > capacity or len(text) % 4:
        raise ValueError("Invalid linked instruction extent")
    if any(not address <= v < address + len(text) for v in symbols.values()):
        raise ValueError("Platform symbol outside its linked extent")
    return text, symbols


def assemble_hw_crypt():
    data, symbols = linked_text(
        ASM_HW_CRYPT, "armv8.5-a", VA_HW_CRYPT, SZ_HW_CRYPT,
        aes_enc_key=VA_AES_ENC_KEY256, aes_dec_key=VA_AES_DEC_KEY256,
        aes_enc_cbc=VA_AES_ENC_CBC, aes_dec_cbc=VA_AES_DEC_CBC,
    )
    if symbols.get("_hw_crypt") != VA_HW_CRYPT:
        raise ValueError("Unexpected platform service address")
    return data + struct.pack("<I", 0xd503201f) * ((SZ_HW_CRYPT - len(data)) // 4)


def assemble_coherency_fix(base_va):
    return linked_text(
        ASM_COHERENCY_FIX, "armv8.2-a", base_va, SHIM_VA + SHIM_REGION - base_va,
        va_vm_first_phys=VA_VM_FIRST_PHYS, va_vm_last_phys=VA_VM_LAST_PHYS,
        va_ptov_table=VA_PTOV_TABLE, va_real_phys_size=VA_REAL_PHYS_SIZE,
        va_gPhysBase=VA_GPHYS_BASE, va_gVirtBase=VA_GVIRT_BASE,
        va_wimg_to_pte_resume=VA_WIMG_TO_PTE + 4,
        va_bzero_phys_next=VA_BZERO_PHYS_NEXT, va_bzero_phys_unmap=VA_BZERO_PHYS_UNMAP,
    )


def apply_platform_services(img):
    hw_bytes = assemble_hw_crypt()
    # 2a. Patch _avp_late_init skip AppleVirtualPlatformSealedRegisters infinite wait
    fo_late = va_to_fo(VA_AVP_LATE_INIT_PATCH)
    assert struct.unpack_from("<I", img, fo_late)[0] == 0xF0FF52A0
    struct.pack_into("<I", img, fo_late, branch(VA_AVP_LATE_INIT_PATCH, VA_AVP_LATE_INIT_EPILOGUE))
    print(f"[BOOT26] Patched _avp_late_init+0x74 @ {VA_AVP_LATE_INIT_PATCH:#x}")

    # 2b. Patch _hw_crypt with corecrypto AES-256-CBC
    fo_hw = va_to_fo(VA_HW_CRYPT)
    assert struct.unpack_from("<III", img, fo_hw) == (0xD503245F, 0xD503237F, 0xD102C3FF)
    img[fo_hw : fo_hw + SZ_HW_CRYPT] = hw_bytes
    print(f"[BOOT26] Patched _hw_crypt @ {VA_HW_CRYPT:#x} ({SZ_HW_CRYPT} bytes)")

    # 2c..f. Patch all 4 xART callPlatformFunction(..., waitForFunction=TRUE) -> waitForFunction=FALSE!
    for label, va in [
        ("_xart_seed_call+0x6c",         0xFFFFFE00089A8B48),
        ("_xart_seed_storage_call+0x6c", 0xFFFFFE00089A8BDC),
        ("_xart_seed_status_call+0x6c",  0xFFFFFE00089A8C70),
        ("_xart_locker_call+0x6c",       0xFFFFFE00089A8D04),
    ]:
        fo = va_to_fo(va)
        orig = struct.unpack_from("<I", img, fo)[0]
        assert orig == 0x52800022, f"{label} @ {va:#x}: expected 0x52800022, got {orig:#x}"
        struct.pack_into("<I", img, fo, 0x52800002)  # mov w2, #0 (waitForFunction = false)
        print(f"[BOOT27] Patched {label:30s} @ {va:#x}: mov w2, #1 -> mov w2, #0")

    # 3. (persistent-keystore.patch) AppleVirtualPlatformXART keeps its real load()/save(): they
    #    reach the keystore through AppleNVMeEAN::ean*, which kernel/interfaces/build.py redirects
    #    into the kext (nvstore_ean.cpp) together with initialize_key (which installs the per-board
    #    xART key and registers the EAN service; it never waits for IOAESAccelerator). Here we only
    #    verify that the kext redirect is in place, so a stale kernel image can never silently
    #    boot with the original initialize_key (which waits forever for IOAESAccelerator).
    for label, va in [
        ("AppleVirtualPlatformXART::initialize_key+4", 0xFFFFFE0008AAD5F4),
    ]:
        fo = va_to_fo(va)
        orig = struct.unpack_from("<I", img, fo)[0]
        assert (orig & 0xFC000000) == 0x14000000, (
            f"{label} @ {va:#x}: expected the nvstore `b` from kernel/interfaces/build.py, got {orig:#x}"
        )
        print(f"[BOOT29] {label:44s} @ {va:#x}: nvstore redirect present ({orig:#010x})")
    for label, va in [
        ("AppleVirtualPlatformXART::load+4",           0xFFFFFE0008AAD76C),
        ("AppleVirtualPlatformXART::save+4",           0xFFFFFE0008AADAC0),
    ]:
        fo = va_to_fo(va)
        orig = struct.unpack_from("<I", img, fo)[0]
        assert orig == 0xD503237F, f"{label} @ {va:#x}: expected pacibsp (0xd503237f), got {orig:#x}"
        print(f"[BOOT29] {label:44s} @ {va:#x}: left intact (persistent xART via keystore)")

    # 4. Patch AppleKeyStore::secureRoot() (0xfffffe00089ae008) to return false immediately.
    #    AppleKeyStore::late_init() calls secureRoot() while holding AppleKeyStore::fWorkLoop,
    #    which calls AppleARMPE::callPlatformFunction("SecureRoot") and blocks forever waiting
    #    for the SecureRootName callback (bypassed for non-sealed bare-metal APFS roots).
    va_sr = 0xFFFFFE00089AE00C
    fo_sr = va_to_fo(va_sr)
    orig_sr = struct.unpack_from("<II", img, fo_sr)
    assert orig_sr == (0xD503237F, 0xA9BD57F6), f"Unexpected AppleKeyStore::secureRoot: {[hex(x) for x in orig_sr]}"
    struct.pack_into("<II", img, fo_sr, 0x52800000, 0xD65F03C0)  # mov w0, #0; ret
    print(f"[BOOT29] Patched AppleKeyStore::secureRoot+4 @ {va_sr:#x}: return false (0)")

    # 5. Patch AppleFairplayTextCrypter::start() (0xfffffe000966eea0) to return false immediately.
    #    It matches IOResources (IOResourceMatch=IOBSD) and synchronously calls
    #    waitForService("com_apple_driver_FairPlayIOKit", {30, 0}). Because FairPlayIOKit never
    #    starts on Pi 5, returning false after 30s leaves its match category unmatched and IOKit
    #    re-runs it for 30s on EVERY publishResource() pass (5x30s = 150s of IOResources stalls:
    #    +29.7s in IOFindBSDRoot !BSD, +12.2s in WindowServer/clocksyncd, +10-15s in loginwindow).
    va_fp = find_fileset_symbol(
        img,
        b"com.apple.IOTextEncryptionFamily",
        b"__ZN24AppleFairplayTextCrypter5startEP9IOService",
    )
    assert va_fp == 0xFFFFFE000966EEA0, f"Unexpected AppleFairplayTextCrypter::start VA: {va_fp}"
    fo_fp = va_to_fo(va_fp)
    orig_fp = struct.unpack_from("<III", img, fo_fp)
    orig_fp_to = struct.unpack_from("<I", img, fo_fp + 0x3C)[0]
    assert orig_fp == (0xD503245F, 0xD503237F, 0xD100C3FF) and orig_fp_to == 0x528003C8, (
        f"Unexpected AppleFairplayTextCrypter::start insns: {[hex(x) for x in orig_fp]} +0x3c={orig_fp_to:#x}"
    )
    struct.pack_into("<II", img, fo_fp + 4, 0x52800000, 0xD65F03C0)  # keep bti c at +0; mov w0, #0; ret
    print(f"[BOOT-SPEED] Patched AppleFairplayTextCrypter::start+4 @ {va_fp + 4:#x}: return false (0)")



def apply_cache_support(img, coh_va):
    # Cortex-A76 non-coherent cache maintenance & NC/WC PTE coherency.
    #    Stock vma2 XNU assumes Apple's coherent fabric (__ARM_COHERENT_IO__) and 128-byte D-cache lines:
    #      a) CleanPoC_DcacheRegion_internal (0xfffffe0009ecd56c) & nobarrier (0xfffffe0009ecd5b8)
    #         step 128B -> skips every other 64B Cortex-A76 line. Replace with CTR_EL0.DminLine loop.
    #      b) _wimg_to_pte (0xfffffe000a082488) creates WCOMB/IO/WTHRU/RT/POSTED* PTEs without
    #         cleaning dirty physmap zero-fill lines from A76 L1/L2 -> later eviction overwrites app
    #         data with 64-byte zero strips. Clean+invalidate managed DRAM page via physmap first.
    #      c) _pmap_set_cache_attributes_priv (0xfffffe000a0924dc) & _pmap_batch_set_cache_attributes_internal
    #         (0xfffffe000a0925a8) only flush to PoC for VM_WIMG_RT (0x16), leaving WCOMB/IO/POSTED*
    #         dirty after PTE update + TLBI. Extend flush trigger to all non-WB WIMG (wimg & 0xc != 0).
    #      d) _bzero_phys_internal (0xfffffe000a0a3600 & 0xfffffe000a0a3640) zeroes managed DRAM via
    #         cacheable physmap even when pp_attr is already non-WB; clean+invalidate after zeroing.
    coh_bytes, coh_syms = assemble_coherency_fix(coh_va)
    img[va_to_fo(coh_va) : va_to_fo(coh_va) + len(coh_bytes)] = coh_bytes
    print(f"[pectin:cache] Injected coherency trampolines @ {coh_va:#x} ({len(coh_bytes)} bytes)")

    # 6a. CleanPoC_DcacheRegion_internal & nobarrier -> dynamic CTR_EL0.DminLine dc civac
    fo_cp1 = va_to_fo(VA_CLEANPOC_INTERNAL)
    orig_cp1 = struct.unpack_from("<12I", img, fo_cp1)
    assert orig_cp1[:2] == (0xD5033F9F, 0xD2800FE9) and orig_cp1[6:9] == (0xD347FC21, 0xD50B7E20, 0x91020000), (
        f"Unexpected CleanPoC_DcacheRegion_internal: {[hex(x) for x in orig_cp1]}"
    )
    struct.pack_into("<I", img, fo_cp1, branch(VA_CLEANPOC_INTERNAL, coh_syms["pectin_clean_poc_dcache_region"]))
    print(f"[pectin:cache] Patched CleanPoC_DcacheRegion_internal @ {VA_CLEANPOC_INTERNAL:#x} -> {coh_syms['pectin_clean_poc_dcache_region']:#x}")

    fo_cp2 = va_to_fo(VA_CLEANPOC_NOBARRIER)
    orig_cp2 = struct.unpack_from("<10I", img, fo_cp2)
    assert orig_cp2[0] == 0xD2800FE9 and orig_cp2[5:8] == (0xD347FC21, 0xD50B7E20, 0x91020000), (
        f"Unexpected CleanPoC_DcacheRegion_nobarrier: {[hex(x) for x in orig_cp2]}"
    )
    struct.pack_into("<I", img, fo_cp2, branch(VA_CLEANPOC_NOBARRIER, coh_syms["pectin_clean_poc_dcache_region_nobarrier"]))
    print(f"[pectin:cache] Patched CleanPoC_DcacheRegion_nobarrier @ {VA_CLEANPOC_NOBARRIER:#x} -> {coh_syms['pectin_clean_poc_dcache_region_nobarrier']:#x}")

    # 6b. _wimg_to_pte -> clean+invalidate managed DRAM page via physmap before NC/WT PTE creation
    fo_wimg = va_to_fo(VA_WIMG_TO_PTE)
    orig_wimg = struct.unpack_from("<4I", img, fo_wimg)
    assert orig_wimg == (0xAA0003E8, 0xD2800380, 0xF2E00C00, 0x12001D08), (
        f"Unexpected _wimg_to_pte prologue: {[hex(x) for x in orig_wimg]}"
    )
    struct.pack_into("<I", img, fo_wimg, branch(VA_WIMG_TO_PTE, coh_syms["pectin_wimg_to_pte_hook"]))
    print(f"[pectin:cache] Patched _wimg_to_pte @ {VA_WIMG_TO_PTE:#x} -> {coh_syms['pectin_wimg_to_pte_hook']:#x}")

    # 6c. _pmap_set_cache_attributes_priv & _pmap_batch_set_cache_attributes_internal:
    #     extend PoC flush from VM_WIMG_RT (0x16) only to all non-WB WIMG (tst wReg, #0xc).
    fo_sca = va_to_fo(VA_PMAP_SET_CACHE_ATTR)
    orig_sca = struct.unpack_from("<4I", img, fo_sca)
    assert orig_sca == (0x71005B3F, 0x54FFF661, 0x71005ADF, 0x54FFF620), (
        f"Unexpected _pmap_set_cache_attributes_priv @ {VA_PMAP_SET_CACHE_ATTR:#x}: {[hex(x) for x in orig_sca]}"
    )
    struct.pack_into(
        "<4I",
        img,
        fo_sca,
        0x721E073F,  # tst w25, #0xc (VM_MEM_NOT_CACHEABLE | VM_MEM_WRITE_THROUGH)
        0x54FFF660,  # b.eq 0xfffffe000a0923ac (skip flush for WB)
        0xD503201F,  # nop
        0xD503201F,  # nop
    )
    print(f"[pectin:cache] Patched _pmap_set_cache_attributes_priv @ {VA_PMAP_SET_CACHE_ATTR:#x}: flush all non-WB WIMG")

    fo_bsca = va_to_fo(VA_PMAP_BATCH_CACHE_ATTR)
    orig_bsca = struct.unpack_from("<3I", img, fo_bsca)
    assert orig_bsca == (0x71005AFF, 0x7A560B24, 0x1A9F07E8), (
        f"Unexpected _pmap_batch_set_cache_attributes_internal @ {VA_PMAP_BATCH_CACHE_ATTR:#x}: {[hex(x) for x in orig_bsca]}"
    )
    struct.pack_into(
        "<3I",
        img,
        fo_bsca,
        0x721E06FF,  # tst w23, #0xc (VM_MEM_NOT_CACHEABLE | VM_MEM_WRITE_THROUGH)
        0x1A9F07E8,  # cset w8, ne (enable Pass 3 cache flush for all non-WB WIMG)
        0xD503201F,  # nop
    )
    print(f"[pectin:cache] Patched _pmap_batch_set_cache_attributes_internal @ {VA_PMAP_BATCH_CACHE_ATTR:#x}: flush all non-WB WIMG")

    # 6d. _bzero_phys_internal post-zeroing: clean+invalidate non-WB pages zeroed via cacheable physmap
    fo_bz_a = va_to_fo(VA_BZERO_PHYS_POST_A)
    orig_bz_a = struct.unpack_from("<I", img, fo_bz_a)[0]
    assert orig_bz_a == 0x34FFE4B9, f"Unexpected _bzero_phys_internal post A: {orig_bz_a:#x}"
    struct.pack_into("<I", img, fo_bz_a, branch(VA_BZERO_PHYS_POST_A, coh_syms["pectin_bzero_phys_post"]))

    fo_bz_b = va_to_fo(VA_BZERO_PHYS_POST_B)
    orig_bz_b = struct.unpack_from("<I", img, fo_bz_b)[0]
    assert orig_bz_b == 0x34FFE2B9, f"Unexpected _bzero_phys_internal post B: {orig_bz_b:#x}"
    struct.pack_into("<I", img, fo_bz_b, branch(VA_BZERO_PHYS_POST_B, coh_syms["pectin_bzero_phys_post"]))
    print(f"[pectin:cache] Patched _bzero_phys_internal @ {VA_BZERO_PHYS_POST_A:#x} & {VA_BZERO_PHYS_POST_B:#x} -> {coh_syms['pectin_bzero_phys_post']:#x}")


def finish(drivers, destination, platform):
    if not __debug__:
        raise RuntimeError("The release checks require Python assertions")
    image = bytearray(drivers.read_bytes())
    platform.verify(image)
    apply_platform_services(image)
    apply_cache_support(image, platform.cache_start)
    platform.verify(image)
    with output_file(destination) as stream:
        stream.write(image)
