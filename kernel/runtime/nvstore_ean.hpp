#pragma once
/* Persistent EAN / xART key store (`PectinNVStoreEAN`) for Raspberry Pi 5.
 *
 * macOS's keystore (AppleVPKeyStore) keeps its device key ("D-key"), the system-key data
 * and all xART lockers in AppleVirtualPlatformXART, which stores them in two EAN images
 * ('xrtC' current / 'xrtP' proposed) of an `AppleNVMeEAN` service. On an Apple virtual
 * machine that service lives on the host's auxiliary storage. The Pi has none, so until
 * now xART load()/save() were patched to no-ops and every boot generated a new D-key.
 *
 * This module provides the missing backend:
 *   - a small dedicated GPT partition on the USB boot
 *     drive, accessed with raw sector I/O through our own PectinUSBStorage driver;
 *   - an A/B metadata journal with CRC32 (data slot is written and flushed before the
 *     metadata page that points to it), so every EAN write / swap is atomic across power
 *     loss;
 *   - an `AppleNVMeEAN` subclass service so Apple's AppleVirtualPlatformXART finds it with
 *     its normal serviceMatching("AppleNVMeEAN") + safeMetaCast; the build redirects the
 *     non-virtual AppleNVMeEAN::ean* entry points to the functions below;
 *   - AppleVirtualPlatformXART::initialize_key replacement: waits until the store is
 *     decided, then installs a stable per-board xART key (SHA-256 over Apple's built-in
 *     entropy and the board's OTP-derived MAC + revision). Stable, NOT secret.
 *
 * If no store partition shows up (other boot media, unprepared drive, `pectin_nv=0`), the
 * service still registers in volatile (RAM-only) mode after a timeout, which is exactly
 * the previous behaviour, so the boot never hangs.
 */

#include <stdint.h>

#include "usb_storage_rp1.hpp"
#include "vma2_kpi.hpp"

namespace pectin::nvstore {

/* Called once from the bring-up entry right after the mailbox is up (Stage 1): reads the board
 * identity and the pectin_nv* boot-args and starts listening for USB disks. Until it has run (and
 * at most 30 s), the keystore's first xART call waits; after it, at most pectin_nv_wait seconds. */
void init() noexcept;

/* Called by PectinUSBStorage after a mass-storage LUN came online. Probes the disk's GPT
 * for the keystore partition on a worker thread. */
void on_usb_disk_attached(const usb_stor::RawDiskRef &ref) noexcept;

/* Called by the NVMe block driver after internal PCIe1 NVMe came online.
 * Probes the startup disk's GPT for the keystore partition on a worker thread. */
void on_nvme_disk_attached() noexcept;

/* After IOFindBSDRoot: logs whether the persistent store was opened on the startup disk of the
 * IOMedia that actually became root (registry entry ID from bootdev::root_resolved). */
void verify_root(uint64_t root_media_id, const char *root_name) noexcept;

}  // namespace pectin::nvstore

/* Entry points that the kext builder branches to from the kernelcache
 * (AppleNVMeEAN::ean* and AppleVirtualPlatformXART::initialize_key, see kernel/interfaces/build.py). */
extern "C" {
uint32_t pectin_nv_ean_get_size(void *self, uint32_t key) noexcept;
uint32_t pectin_nv_ean_get_update_count(void *self, uint32_t key) noexcept;
pectin::IOReturn pectin_nv_ean_read(void *self, uint32_t key, void *buf, uint32_t len) noexcept;
pectin::IOReturn pectin_nv_ean_read_md(void *self, uint32_t key, pectin::IOMemoryDescriptor *md,
                                     uint32_t len) noexcept;
pectin::IOReturn pectin_nv_ean_write(void *self, uint32_t key, void *buf, uint32_t len) noexcept;
pectin::IOReturn pectin_nv_ean_write_md(void *self, uint32_t key, pectin::IOMemoryDescriptor *md,
                                      uint32_t len) noexcept;
pectin::IOReturn pectin_nv_ean_swap(void *self, uint32_t key_a, uint32_t key_b) noexcept;
pectin::IOReturn pectin_nv_ean_erase(void *self, uint32_t key) noexcept;
void pectin_nv_xart_initialize_key(void *xart) noexcept;
}
