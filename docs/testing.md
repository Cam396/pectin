# Testing the runtime

Run host checks from the repository root on the build Mac. Use the same `BOARD` and `PROFILE` as the [build](runtime.md#choose-a-board-and-graphics-profile). Tests on the Mac can validate files and driver logic. Only a board test exercises the Pi’s physical devices.

## Host checks

`make test` runs verification and the main suites below. For a focused check, select a target such as `make BOARD=pi5-usb PROFILE=compat test-drivers`.

| Target | Coverage |
| --- | --- |
| `verify` | Board configuration, platform identity, boot wordmark, signatures, bundled notices and output manifest |
| `test-notices` | Inclusion of the project license and third-party notices, plus rejection of missing or outdated notices |
| `test-boot` | The [pectin-boot utility](../tools/storage/boot/README.md#tests) using simulated disks |
| `test-fileset` | Kernel image layout, bindings and device trees |
| `test-drivers` | Hardware interfaces using simulated inputs and board trees |
| `test-wifi` | Firmware data, scan results, network selection and packet handling |
| `test-metal` | Signed plug-in and Metal operations, including the architecture slice checks |
| `test-graphics` | Offline V3D command generation, shaders and compositing |
| `test-hevc` | [Buffer layout](../drivers/video/hevc_layout.c), CABAC commands and SAND pixel conversion |

Run `make test-cpu` separately with `qemu-system-aarch64` installed. It exercises CPU startup and exception handling without Apple media.

### Verifying HEVC tables

The [generator](../tools/hevc/contexts.py) checks the SHA-256 digest of the [HM-16.22 header](https://vcgit.hhi.fraunhofer.de/jct-vc/HM/-/raw/HM-16.22/source/Lib/TLibCommon/ContextTables.h) and selects the Main and Main 10 values by syntax element. It groups the B, P and I initializers in hardware order. See the [HEVC credits](../ACKNOWLEDGMENTS.md#hevc) for the sources and license.

Create the `build/` directory if needed. Save the header as `build/ContextTables.h` and run these commands from the repository root.

```sh
python3 -B tools/hevc/contexts.py build/ContextTables.h > build/cabac.h
cmp build/cabac.h media/hevc/lib/cabac.h
make test-hevc
```

A successful `cmp` prints nothing. The [command test](../tests/hevc/contexts.c) covers all three slice types, both initialization flag values and every signed 8-bit quantizer value. It compares a digest of the resulting commands with the expected digest in the [Makefile](../Makefile). Playback requires a separate hardware test.

## On the board

Use the [hardware results](status.md) to choose an appropriate comparison. Start with the checks relevant to the change.

- In **System Information**, check the Raspberry Pi model, memory, four active cores, startup disk and connected devices. `sysctl hw.model hw.ncpu hw.memsize` reports the macOS model identifier, CPU count and memory in bytes.
- For display changes, switch resolutions in System Settings and check pointer alignment on each display. Verify both displays after a reconnect.
- For physical I/O, follow the [header checks](header.md#verification) or [fan monitoring steps](cooling.md#monitoring-and-manual-boosts).

### NVMe health

Build the [read-only health check](../tests/pi/nvme_smart.c) on the Mac.

```sh
mkdir -p build/tests
xcrun clang -O2 tests/pi/nvme_smart.c -framework IOKit -framework CoreFoundation -o build/tests/nvme-smart
```

Copy the executable to the CM5. Use `diskutil list` to identify the NVMe drive. Run `./nvme-smart disk0` only if its whole-disk identifier is `disk0`. The output gives temperature in kelvin, warning flags and wear indicators. The driver refreshes the health log every 30 seconds. A failed refresh can temporarily leave readings unavailable.

## Comparing Metal output

Build the windowless tests on an Apple silicon Mac. Run the comparison tests on both machines using the same binaries and, where possible, the same macOS build. Wait for startup activity to settle before comparing timings.

```sh
mkdir -p build/tests
for probe in arithmetic queue mip_views readers pressure capabilities; do
    xcrun clang -O2 -fobjc-arc "tests/pi/$probe.m" \
        -framework Metal -framework Foundation -framework IOKit \
        -o "build/tests/$probe" || exit 1
done
xcrun clang -O2 -fobjc-arc -DPRESSURE_LARGE tests/pi/pressure.m \
    -framework Metal -framework Foundation -o build/tests/pressure640
```

Run the following from the directory containing the executables. Compare the output to the reference values before comparing timings.

| Command | What it checks |
| --- | --- |
| `./arithmetic` | 5,120 arithmetic and threadgroup results |
| `./queue` and `./queue --dots` | Rendering with compute, followed by a separate packed integer workload |
| `./mip_views` | Sampling a whole mip chain and its base image after writes |
| `./readers` | Draws sharing input buffers and textures, followed by an overwrite |
| `./pressure` and `./pressure640` | Two 32 × 32 draws per program, using 192 and 640 intermediate values respectively |

The first pressure draw includes compilation and pipeline creation. The second reuses the pipeline. Expect zero mismatched pixels. Record the device, OS build and cache state. An offscreen draw time cannot predict desktop frame rate.

Run the capability checks **on the Pi only**. Each invocation checks one group of V3D responses in a fresh process.

```sh
for group in families features textures limits architecture; do
    ./capabilities "$group" || exit 1
done
```

### Testing texture views on hardware

The [compute test](../tests/metal/compute_levels.m) checks whether an existing view reflects changes to its parent texture. The [vertex test](../tests/metal/vertex_views.m) alternates two channel orders within one pipeline. Build on the Mac and run each executable on both machines.

```sh
mkdir -p build/tests
for probe in compute_levels vertex_views; do
    xcrun clang -O2 -Wall -Werror -fobjc-arc -framework Foundation -framework Metal \
        "tests/metal/$probe.m" -o "build/tests/$probe" || exit 1
done
```

### Fixed pipelines and compositing

After building graphics, run `bash tests/pi/build-fixed.sh` on the Mac. Copy `build/tests/fixed/probe` to the Pi and run `./probe > frames.bgra`. The program checks nine 64 × 64 BGRA images, writes raw pixels to the file and reports errors on standard error.

For a separate blur check, run `make test-graphics` on the Mac. Copy `build/tests/graphics/mfws` to the Pi and run `./mfws --hw --coverage`.

## Graphics tracing

For diagnostic builds, set `PECTIN_GRAPHICS_DIAGNOSTICS=1` on both build and test commands. This changes the signed plug-in. Rebuild and verify the matching kernel before deploying the pair.

Run a test twice with `MF_QHASH=1` in its environment to compare shader fingerprints, `cached` and `compile_us`. A disk cache hit on the second launch should retain the fingerprint and report zero compiler time. Rebuilding the driver can change the cache key.

For CPU diagnostics, set `PECTIN_EL2_DIAGNOSTICS=1` during both build and verification. This enables additional IORegistry snapshots during the first hour of uptime. Both diagnostic options default to off.
