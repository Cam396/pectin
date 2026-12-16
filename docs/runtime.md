# Building the runtime

Use an Apple silicon Mac to build the startup files and signed Metal plug-in for an existing **macOS 27.2.1 (26B131)** installation. The manual build uses locally supplied Apple software and firmware. It writes to `build/` and leaves the target drive untouched.

See [runtime distribution](#runtime-distribution) for the macOS license restrictions and third-party notices.

For a new drive, use the [guided installer](../tools/prepare/README.md). It selects the board at startup.

## Local prerequisites

- Xcode with the macOS SDK and command-line tools, Python 3, Git, Meson, Ninja and the device tree compiler (`dtc`).
- Homebrew LLVM and LLD under `/opt/homebrew`, GNU Make as `gmake` and the `aarch64-elf-` GCC and binutils tools.
- Paths without spaces for both the repository and the input directory.

Run commands from the repository root. Place the inputs under `inputs/` or set `PECTIN_INPUTS` to an absolute path. Keep these files outside version control.

| Input path | Required contents |
| --- | --- |
| `apple/` | Unpacked `vma2_raw.img`, `DeviceTree.vma2macosap.bin` and the four 26B131 trust caches named by [the kernel builder](../kernel/build.py) in `CACHES`, each with the suffix `.trustcache` |
| `firmware/` | The [device trees](#device-trees), `bcm4345c0_fw.hpp` and the `brcmfmac43455-sdio` files ending in `.bin`, `.clm_blob` and `.txt` |
| [`mesa-26.3.2.tar.xz`](https://archive.mesa3d.org/mesa-26.3.2.tar.xz) | Original Mesa archive, checked by [the Mesa build](../third_party/mesa/build.sh) |
| `pydeps/` | Python modules for Mako, MarkupSafe, packaging and PyYAML |
| `webkit/` | Unmodified [CMBaseObjectSPI.h](https://raw.githubusercontent.com/WebKit/WebKit/956f84cfdc69442db08021f699979c0f62757b34/Source/ThirdParty/libwebrtc/Source/webrtc/webkit_sdk/WebKit/CMBaseObjectSPI.h) and [VTVideoDecoderSPI.h](https://raw.githubusercontent.com/WebKit/WebKit/956f84cfdc69442db08021f699979c0f62757b34/Source/ThirdParty/libwebrtc/Source/webrtc/webkit_sdk/WebKit/VTVideoDecoderSPI.h) for HEVC. The build checks both [SHA-256 digests](../media/hevc/spi/HEADERS.sha). |
| `tf-a-2.16.0.tar.gz` | Gzipped Git archive of TF-A commit `87cc230066271910096e025cf07376dba6c361d8` with the commit ID preserved and files at the archive root |
| `reference.json` | Matching installation profile with kernel arguments, configuration, signature records and version 1 persistent storage metadata |
| `cmdline.txt`, `pi500/cmdline.txt` or `cm5-nvme/cmdline.txt` | Root partition selection for the target installation, as shown below |
| `tests/fisheye_coreimage.ci.metal` | Local shader fixture for the Metal host tests |

Board discovery requires `pectin_pi5=1` in the `arguments` field of `reference.json`. The installation profile also controls dual HDMI (`pectin_dual_hdmi`), HDMI audio (`pectin_hdmi_audio`) and the [camera](../drivers/camera/cam_rp1_csi.hpp) (`pectin_cam`).

### Device trees

All manual builds require these files in `firmware/`.

- `bcm2712-rpi-5-b.dtb`
- `bcm2712d0-rpi-5-b.dtb`
- `bcm2712-rpi-cm5-cm5io.dtb`
- `bcm2712-rpi-cm5l-cm5io.dtb`

The builder copies additional `bcm2712*.dtb` files from that directory. The [manifest generator](../tests/runtime.py) also requires `bcm2712-rpi-500.dtb` for the 500 series and the universal installer. See [tested configurations](status.md#tested-configurations) for the device trees used in hardware tests.

## Choose a board and graphics profile

| Board setting | Firmware configuration | Root selection relative to the input directory |
| --- | --- | --- |
| `BOARD=pi5-usb` (default) | [Pi 5 with USB storage](../config/pi5-usb.txt) | `cmdline.txt` |
| `BOARD=pi500` | [Raspberry Pi 500 / 500+](../config/pi500.txt) | `pi500/cmdline.txt` |
| `BOARD=cm5-nvme` | [CM5 IO Board with PCIe NVMe](../config/cm5-nvme.txt) | `cm5-nvme/cmdline.txt` |

Use the partition UUID for the target macOS installation. Disk numbers can change when more drives are connected. The CM5 profile enables PCIe and requires an NVMe controller that accepts 4 KiB memory pages.

| Graphics setting | Pi 5 output | CM5 output | 500 series output |
| --- | --- | --- | --- |
| `PROFILE=pectin` (default) | `build/output/` | `build/cm5-nvme/output/` | `build/pi500/output/` |
| `PROFILE=compat` | `build/compat/` | `build/cm5-nvme/compat/` | `build/pi500/compat/` |

The default profile builds `PectinMetal.bundle`. Use `compat` for installations that use the earlier plug-in identity. The [hardware results](status.md) use that compatibility profile. Build one configuration at a time because they share compiler intermediates.

## Build and verify

For the default Pi 5 build, run each command after the previous one succeeds.

```sh
make
make test
```

For a CM5 using the compatibility plug-in, use the same settings on every invocation.

```sh
make BOARD=cm5-nvme PROFILE=compat
make BOARD=cm5-nvme PROFILE=compat test
```

Both `make` and `make test` verify the board configuration, root selection, Apple platform identity, bundle signature and kernel signature records for both architectures. They also compare the [bundled notices](#runtime-distribution) with the source files and regenerate `SHA256SUMS`. To repeat these checks without rebuilding, run `make verify` with the same board and profile settings.

To check the files against an **existing** manifest before regenerating it, run this from the repository root for the default Pi 5 output. Substitute the corresponding output directory for another configuration.

```sh
(cd build/output && shasum -a 256 -c SHA256SUMS)
```

| Output | Destination |
| --- | --- |
| `BOOT/` | Raspberry Pi firmware volume on the target disk |
| `Library/GPUBundles/` | `/Library/GPUBundles/` on the macOS Data volume |
| `SHA256SUMS` | Keep with the build for checking installed files |

**Update the kernel and signed plug-in together, including for `compat`.** Both must agree on the GPU and display service names. Rebuilding or signing the plug-in can also change the hashes the kernel expects. A random boot seed makes kernel images differ between builds. Compare a deployed file with its own build manifest.

The [compatibility rules](../kernel/translation/compatibility_26b131.py) adapt Apple’s release-specific image for the BCM2712. See [acknowledgments](../ACKNOWLEDGMENTS.md) for the kernel and driver foundations. Keep AMFI signature enforcement enabled. The [image builder](../kernel/image.py) rejects overrides. An adapted kernel cannot provide the same security guarantees as an Apple hardware installation.

## Runtime distribution

The [MIT license](../LICENSE) covers original pectin code and documentation. A built kernel incorporates Apple software and device firmware supplied separately. The board’s device trees also have their own licensing terms.

- **macOS.** [Section 2.J of Apple’s macOS agreement](https://www.apple.com/legal/sla/docs/macOSGoldenGate.pdf#page=5) prohibits installing, using or running macOS on non-Apple computers and enabling others to do so.
- **Firmware.** The [Cypress terms](../third_party/licenses/cypress.txt) limit binary distribution to use with Cypress integrated circuits. The [Bluetooth package](https://github.com/RPi-Distro/bluez-firmware/blob/6851250bf9d51ff50e3c5b2cf2111e2419d4335b/debian/copyright#L6-L12) describes permission to distribute firmware with BlueZ. That permission does not establish a right to redistribute the Bluetooth firmware in a pectin image.
- **HEVC.** The [HM reference license](../third_party/licenses/hm.txt) grants no patent rights.

Each signed Metal bundle includes `Contents/Resources/THIRD_PARTY_NOTICES.txt`. It combines pectin’s license and the [third-party notices](../third_party/licenses/). Keep the complete bundle with the runtime. When distributing a component separately, include its applicable notices and comply with its license. A successful build or signature check does not grant permission to redistribute an image.

## Updating an existing installation

Preserve the working kernel, matching plug-in, configuration and manifest until the replacement reaches the desktop. Keep the disk’s own root selection and persistent storage. Saved credentials are tied to the board and may be unavailable if you move a system disk to another Pi.

### Maintaining the boot volume

On the tested Pi 5 and CM5 drives, `BOOT` is a FAT32 EFI System Partition. The Pi firmware reads it directly. macOS normally leaves it unmounted, so it can be absent from Finder.

On the board, use [pectin-boot](../tools/storage/boot/README.md) to identify the physical drive and partition. Listing and status work without setup. Mount with administrator authorization or use the tool’s optional setup. With multiple drives, confirm the identifiers and use the same selector for each operation. Copy files only to the verified mount point.

### Restarting a test board

1. After an update, unmount and remount `BOOT`. Check the installed files and matching plug-in against the build manifest.
2. Unmount `BOOT` after verification. If you have made no changes and it is already unmounted, leave it that way.
3. **Confirm the correct partition is unmounted immediately before restarting.** If the volume is busy, close open files and leave its directory before retrying. Do not restart after a failed unmount.

After startup, check that Finder loads, the intended system disk is active and the expected graphics driver is in use. See [testing the runtime](testing.md) for targeted checks.

## Common build problems

| Symptom | Check |
| --- | --- |
| Missing root selection | Confirm `PECTIN_INPUTS`, the board setting and the corresponding nonempty `cmdline.txt`. |
| Kernel or archive rejected | Confirm the macOS build and original archive versions. The build checks their identities before proceeding. |
| Signature or plug-in mismatch | Verify the same board and profile you built. Rebuild the pair if either component changed. |
| Unexpected hardware name | `VirtualMac2,1` is the macOS model identifier. System Information also shows the Raspberry Pi product name. A model change can reset the [computer name](https://support.apple.com/guide/mac-help/mchlp2322/mac) and network preferences. |

[Test the runtime](testing.md) · [Hardware results](status.md) · [40-pin header](header.md) · [Cooling and monitoring](cooling.md)
