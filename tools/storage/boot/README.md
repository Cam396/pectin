# pectin-boot

Find, inspect, mount or unmount a volume named `BOOT` on a Raspberry Pi running pectin. Run the commands on the board, in Terminal or over SSH. Building or starting pectin does not install this optional tool.

## Find a drive

Run these read-only commands from the repository root without setup or administrator access.

```sh
tools/storage/boot/pectin-boot list
tools/storage/boot/pectin-boot status
```

`list` shows eligible drives with their disk and partition identifiers, connection type, capacity, model and mount state. `status` shows the selected volume's UUIDs and current mount point. BOOT normally stays unmounted after startup.

| Command | Selection |
| --- | --- |
| `pectin-boot status` | BOOT on the drive backing the running macOS installation |
| `pectin-boot status disk7` | BOOT on the specified physical drive |
| `pectin-boot status disk7s3` | That specific partition, after checking it is BOOT |

Use identifiers from your own listing. Disk numbers can change after reconnecting a drive. The same optional selector works with `mount` and `unmount`. Selection applies to **one command**. If you mounted `disk7`, specify `disk7` again to unmount it.

The tool looks for a FAT32 volume named `BOOT` with the EFI System Partition type on a physical GPT drive. The Pi uses its native firmware to read the files. A separate boot drive does not need to contain macOS. Select it explicitly when it differs from the macOS drive.

With no selector, the tool follows the running system's APFS physical store. It stops if it cannot identify one drive or if that drive has no matching partition. If a drive has multiple matching partitions, select the exact partition. The tool never picks the first available drive.

## Optional passwordless access

**Only grant access to someone you trust with boot files on every eligible drive.** The authorized account can mount BOOT on any matching drive connected now or later. A writable mount allows the next kernel to be replaced. Other processes with write access could change files while BOOT is mounted.

An administrator can enable access for one account on the board. Review [the command](pectin-boot) and [setup](setup.sh) in a trusted checkout. This example authorizes the user running the command. To select a different local user, replace `"$(id -un)"` with their short name.

```sh
cd tools/storage/boot
sudo ./setup.sh install "$(id -un)"
```

Setup installs three files. It stores no drive identifiers and requires no connected target.

| Installed path | Purpose |
| --- | --- |
| `/usr/local/bin/pectin-boot` | Link to the installed command |
| `/usr/local/libexec/pectin-boot` | Root-owned copy independent of the checkout |
| `/private/etc/sudoers.d/pectin-boot` | Permission to run the helper with `mount` or `unmount` and an optional disk or partition identifier |

Setup requires root-controlled installation directories, an existing sudoers include directory and [sudo 1.9.10 or later](https://man.freebsd.org/cgi/man.cgi?manpath=macOS+26.7&query=sudoers&sektion=5) for argument matching. It validates the rule with `visudo` and refuses to replace existing files. It leaves the main sudoers file, partition types, firmware and automatic mount settings unchanged.

## Mount and unmount

After setup, use the short form for the current macOS drive.

```sh
pectin-boot mount
# Complete your work and verify the files before unmounting.
cd "$HOME"
pectin-boot unmount
```

For another drive, use its identifier throughout.

```sh
pectin-boot list
pectin-boot mount disk7
# Use the mount point printed by the tool.
cd "$HOME"
pectin-boot unmount disk7
pectin-boot status disk7
```

The mount is hidden from Finder. Check that the command succeeded and use the **reported mount point**. If another drive already uses `/Volumes/BOOT`, macOS may choose a different path. In non-interactive SSH sessions, use the full command path, for example `/usr/local/bin/pectin-boot list`.

The tool targets the selected partition by its device identifier so two clones can share UUIDs. It checks the partition and FAT UUIDs again after each operation. Keep the drive connected until the command finishes. If a command fails, check the volume's state before continuing. Close open files on a busy volume and retry. The tool never forces an unmount.

Follow the [runtime verification procedure](../../../docs/runtime.md#restarting-a-test-board) after writing. **Confirm BOOT is unmounted before restarting.**

## Remove access

Unmount any volumes you opened. From the tool directory on the board, run the following as an administrator.

```sh
sudo ./setup.sh uninstall
```

This removes the authorization, command and helper. It leaves boot files untouched. Before upgrading, use the previous version's uninstall command to remove its files.

## Tests

Run `make test-boot` from the repository root on macOS. The tests use simulated disks, a temporary installation tree and the system's sudoers syntax checker. They require no administrator access.
