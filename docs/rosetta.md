# Rosetta 2 (experimental)

macOS can run Intel (x86_64) apps on the Pi through Apple's Rosetta 2. It works but runs slowly. Translated code runs 8 to 80 times slower than native, depending on the program. Use it for the occasional tool or app that has no Apple silicon build.

The results below were measured on [Project Malum](https://github.com/Cam396/ProjectMalum), which carries the same changes. They have not yet been repeated on a pectin build.

## What pectin supplies

The Cortex-A76 lacks several features that Rosetta relies on.

| Rosetta needs | Cortex-A76 | pectin |
| --- | --- | --- |
| The kernel's x86_64 exec gate, which reads AIDR_EL1 | No Apple bits | The [EL2 shim](../kernel/shim/el2.c) answers AIDR_EL1 reads with the bits the gate checks. This is on by default. Build with `PECTIN_EL2_ROSETTA_AIDR=0` to leave it out. |
| FEAT_FlagM and FlagM2 (`CFINV`, `RMIF`, `SETF8`, `SETF16`, `AXFLAG`, `XAFLAG`) | Missing | Emulated in the [EL1 shim](../kernel/translation/flagm.h) |
| FEAT_FRINTTS and FEAT_JSCVT | Missing | Already emulated in the EL1 shim for JavaScriptCore |
| Apple's TSO memory-ordering mode | Missing | Every translated thread runs on CPU 3. Translated threads therefore never run in parallel and cannot observe each other's reordering. |
| Apple IMPDEF registers on a translated thread's kernel entry and exit, and AFPCR_EL0 | Missing | Reads return 0 and writes are ignored. The entry and exit accesses are patched to inline instructions so that they do not trap. |

## Apple software

pectin does not ship Rosetta. Two parts are required:

1. **The Rosetta runtime** in `/Library/Apple/usr/libexec/oah/`. On a Mac, `softwareupdate --install-rosetta --agree-to-license` installs it. It is untested whether Apple's update server offers it to the Pi. Copying `/Library/Apple/usr/libexec/oah` from your own Mac running the same or a newer macOS works.
2. **The Rosetta cryptex**, which holds the x86_64 system libraries. It is a disk image inside the macOS IPSW. For 27.2.1 (26B131) it is `141-12278-177.dmg`. Copy its contents as plain files into `/System/Volumes/Preboot/Cryptexes/Rosetta`, so that the folder holds `System` and `usr` as on a Mac.

After that, `arch -x86_64 /usr/bin/true` should exit with status 0 and Intel apps should open normally. AVX, AVX2 and FMA are only available when the app runs with `ROSETTA_ADVERTISE_AVX=1` in its environment.

## Results

These were measured on a Pi 5 running at 3.1 GHz:

- `perl`, `python3`, `bzip2` (four copies at once) and the Intel-only `jq` release produced output identical to the native tools.
- An AppKit and Core Animation app opened its window and animated.
- An SSE2, SSE4.2, AVX and AVX2 test produced the expected results.
- A TSO litmus suite with four pairs of threads (message passing, load buffering and store buffering with `MFENCE`) produced no forbidden outcomes.

| Job | Native | x86_64 | Slowdown |
| --- | ---: | ---: | ---: |
| gzip, 48 MiB of text | 1.6 s | 13.0 s | 8× |
| sqlite3, 1,000,000-row script | 3.8 s | 184 s | 48× |
| bzip2, 48 MiB of text | 3.7 s | 297 s | 81× |

Most of the slowdown comes from FlagM. Rosetta follows nearly every flag-setting x86 instruction with `CFINV` or `RMIF`, and the A76 traps each one. Tight loops take an exception every few instructions. Native code is unaffected.

## Known limits

- **Some x86 floating-point code computes wrong values.** Apple cores provide a mode, set through AFPCR_EL0, in which scalar floating-point instructions preserve the upper half of the destination register, as x86 SSE does. Rosetta relies on that mode and the A76 lacks it. As a result, translated `addsd` and `minsd` (at least) clear the upper 64 bits of the XMM register, which x86 preserves. Node.js 22 breaks, most likely because of this. Do not rely on numeric results from x86 apps without checking them.
- **One CPU.** All x86 threads of all x86 processes share CPU 3. Multithreaded Intel apps do not scale.
- **Threads are bound at their first trap into the shim.** Rosetta code traps within microseconds of starting. A thread that never executes a trapping instruction stays unbound.
- **PF and AF read as 0.** Rosetta keeps the x86 parity and adjust flags in Apple-only NZCV bits. Code that tests parity after a floating-point compare, such as `ucomisd` followed by `jp`, takes the wrong branch.
- **MXCSR flush-to-zero and denormals-are-zero are ignored.** AFPCR_EL0 writes are dropped.
- Rosetta for Linux virtual machines is unavailable.
