# Working on pectin

pectin runs macOS directly on Raspberry Pi hardware. It adapts Apple's kernelcache and injects drivers into a separate boot image. Additional user-space components, such as the Metal driver, are installed separately. Apple's original system files remain untouched.

The standard Raspberry Pi 5 with 8 GB of RAM is our reference board. When possible, also test on other models such as the CM5, Pi 500 and Pi 500+, and vary the RAM size and boot drive.

Start with [README.md](README.md). Verify release-specific assumptions against the build you are targeting. Keep this checkout usable on its own.

## Design philosophy

Aim for the experience Apple would deliver if it officially supported Raspberry Pi hardware.

Follow macOS conventions for user interaction, system integration and application compatibility. Respect Raspberry Pi conventions for hardware, firmware, configuration and expandability. Prefer native integration wherever possible. Preserve the identity and capabilities of the Raspberry Pi.

**Honor both sets of conventions whenever possible.** When they conflict, verify the constraints on each platform and compare how the options affect users and existing installations. In the relevant subsystem documentation, explain what you chose, why, which alternatives you considered and what tradeoffs you accepted.

| Area | Design goal |
| --- | --- |
| System Information | Report the actual Raspberry Pi model, memory and processor. |
| Wi-Fi and Bluetooth | Use native macOS menus, pairing dialogs and network settings. |
| Displays | Let users configure resolution, scaling and refresh rate in System Settings. |
| Cooling | Follow the Raspberry Pi firmware fan curve by default and expose temperature and fan speed to macOS apps. |
| GPIO | Preserve the Raspberry Pi pinout and GPIO numbering while providing native macOS interfaces. |
| Boot | Respect Raspberry Pi firmware, boot order and `config.txt` while keeping macOS startup quiet and familiar. |
| Applications | Make existing macOS apps work without Pi-specific modifications. |
| Branding | Avoid unnecessary pectin branding, custom control panels and replacement utilities. |

### Hardware identity and capabilities

Prefer information obtained directly from the hardware or firmware. Discover values at runtime whenever possible. Avoid hardcoded identities, fabricated measurements and unsupported capability claims.

Compatibility with macOS may require translating, synthesizing or overriding reported information. Allow such exceptions when justified by a verified requirement. Keep them as narrowly scoped as possible and document their purpose, tradeoffs and impact.

A capability may be provided through hardware, software or a combination of both, provided its advertised behavior is implemented correctly.

## Before implementing

- **Explain non-obvious tradeoffs, constraints and departures from existing patterns before coding. Get the user's approval before choosing a fallback.**
- Start from a documented requirement, reproduced failure or verified interface. Check exact names, case, values, units and layouts against specifications, SDK headers or observed data. Resolve uncertainty with a focused test or diagnostic. Avoid speculative code paths.
- Preserve platform identity, compatibility with existing disks, AMFI enforcement and user consent. Investigate failed integrity checks before changing expected values.
- Before removing a workaround, identify its trigger and test both the normal and affected paths.

## Project structure

Group code by responsibility and lifetime. Separate build-time work from runtime work. Choose languages and file boundaries to suit the interface. Follow nearby conventions.

| Area | Responsibility |
| --- | --- |
| [kernel/](kernel/) | Kernel translation, ABI bindings, driver injection, startup and image assembly |
| [config/](config/) and [platform/](platform/) | Firmware profiles, shared board support and device trees |
| [drivers/](drivers/) | Kernel drivers grouped by hardware subsystem |
| [graphics/](graphics/) and [media/](media/) | User-space graphics, shader compilation, compositing and video decoding |
| [tools/](tools/README.md) | Installer and utilities grouped by subsystem. Document where each runs, what it changes and required privileges. |
| [tests/](tests/) and [docs/](docs/) | Regression tests, hardware probes, guides and measured limitations |

Follow the language's filename conventions and nearby examples, such as `snake_case` for C++ and `UpperCamelCase` for Swift types and their files. Use `pectin` for the project and C++ namespace, `Pectin` for globally registered classes, `PECTIN_` for environment variables and `pectin_` for boot arguments. Trace callers and persistent identifiers before renaming inherited symbols.

## Third-party work and licenses

The [MIT license](LICENSE) covers original pectin code and documentation. Third-party material retains its own terms. Read [ACKNOWLEDGMENTS.md](ACKNOWLEDGMENTS.md) and the [distribution notes](docs/runtime.md#runtime-distribution) before importing or replacing material.

- **Dependencies.** Discuss new dependencies with maintainers before adopting them in place of independent work. Keep upstream archives external. Pin and verify inputs, track patches and build scripts in [third_party/](third_party/), and keep manual builds and [installer downloads](tools/prepare/sources.py) in sync.
- **Adaptations.** Record the upstream path and revision or digest, pectin destination, retained material and modifications. Link both implementations when comparing them. Review mixed files function by function. Renaming or translating code leaves its origin unchanged. Preserve credit when authorship is uncertain.
- **Independent implementations.** Design from verified interfaces and observable requirements. Record influential references even when no code is copied.
- **Attribution.** Preserve copyright, license and modification notices alongside adapted material. Update `ACKNOWLEDGMENTS.md` for significant contributions and required credits. Retain Cam396's Project Malum credit for the kernelcache approach and reused work.
- **Packaged notices.** Recheck generated data, headers and statically linked components when dependencies or build options change. Add notice texts to [third_party/licenses/](third_party/licenses/) and register them in [graphics/metal/notices.py](graphics/metal/notices.py). Run `make test-notices`, then rebuild and verify affected bundles. Never edit a signed bundle in place.

Keep Apple media, firmware blobs, local inputs, build outputs, credentials and lab data out of Git. Build and signature checks grant no redistribution rights.
