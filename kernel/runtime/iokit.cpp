#include "vma2_kpi.hpp"

/* Darwin ARM64 variadic ABI trampoline:
 *   x0 = fmt, x1 = const uint64_t *args, x2 = count
 * Places args[0..count-1] sequentially at [sp + 0..], 16-byte aligned, then calls kpi_IOLog. */
__asm__(
    ".text\n"
    ".balign 4\n"
    ".global pectin_darwin_iolog_tramp\n"
    "pectin_darwin_iolog_tramp:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  cbz x2, 2f\n"
    "  lsl x3, x2, #3\n"
    "  add x3, x3, #15\n"
    "  and x3, x3, #~15\n"
    "  sub sp, sp, x3\n"
    "  mov x4, #0\n"
    "1:\n"
    "  ldr x5, [x1, x4, lsl #3]\n"
    "  str x5, [sp, x4, lsl #3]\n"
    "  add x4, x4, #1\n"
    "  cmp x4, x2\n"
    "  b.lo 1b\n"
    "2:\n"
    "  bl kpi_IOLog\n"
    "  mov sp, x29\n"
    "  ldp x29, x30, [sp], #16\n"
    "  ret\n"
);

/* Match XNU's exact lock order (OSKext::sKextLock -> OSMetaClass::sStalledClassesLock) around
 * every custom OSMetaClass registration. XNU's OSKext::loadKextWithIdentifier() takes sKextLock
 * before calling OSRuntimeInitializeCPP() -> OSMetaClass::preModLoad() (sStalledClassesLock),
 * while OSMetaClass::postModLoad() calls OSKext::lookupKextWithIdentifier() (sKextLock) before
 * releasing sStalledClassesLock. Calling preModLoad() directly without holding sKextLock causes
 * an intermittent AB-BA deadlock with concurrent boot kext loads (apfs/nfs/IOKit matching). */
extern "C" void *kpi_OSMetaClass_preModLoad(const char *kmodName) {
    pectin::IORecursiveLock *klk = kpi_OSKext_sKextLock;
    if (klk) kpi_IORecursiveLockLock(klk);
    void *handle = kpi_OSMetaClass_preModLoad_raw(kmodName);
    if (!handle && klk) kpi_IORecursiveLockUnlock(klk);
    return handle;
}

extern "C" int kpi_OSMetaClass_postModLoad(void *loadHandle) {
    const int rc = kpi_OSMetaClass_postModLoad_raw(loadHandle);
    if (loadHandle) {
        pectin::IORecursiveLock *klk = kpi_OSKext_sKextLock;
        if (klk) kpi_IORecursiveLockUnlock(klk);
    }
    return rc;
}
