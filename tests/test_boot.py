"""Exercise the macOS CLI and setup in a private tree. No sudo or real disks."""
from pathlib import Path
import os
import plistlib
import re
import subprocess
import tempfile
import unittest


SOURCE = Path(__file__).resolve().parents[1] / "tools/storage/boot"
PART = "11111111-1111-1111-1111-111111111111"
FAT = "22222222-2222-2222-2222-222222222222"
ROOT = "33333333-3333-3333-3333-333333333333"


class BootTool(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir="/tmp")
        self.addCleanup(temp.cleanup)
        self.base = Path(temp.name)
        self.cli = self.base / "usr/local/bin/pectin-boot"
        self.helper = self.base / "usr/local/libexec/pectin-boot"
        self.rule = self.base / "private/etc/sudoers.d/pectin-boot"
        self.config = self.base / "private/etc/pectin-boot.conf"
        for path in (self.cli, self.helper, self.rule):
            path.parent.mkdir(parents=True)

        # Redirect only the test copies. Production has no command or path overrides.
        commands = ("diskutil", "ioreg", "sudo", "sync", "visudo", "id", "stat", "install")
        for name in ("pectin-boot", "setup.sh"):
            src = (SOURCE / name).read_text()
            src = re.sub(r"/usr/local\b|/private\b", lambda m: str(self.base) + m[0], src)
            src = src.replace(" /usr ", f" {self.base}/usr ")
            for cmd in commands:
                src = re.sub(r"/(?:usr/)?s?bin/" + cmd + r"\b", str(self.base / cmd), src)
            src = src.replace("EUID", "TEST_UID")
            self.executable(name, src)
        self.executable("ioreg", 'cat "$LAB/registry"')
        self.executable("sync", 'echo sync >> "$LAB/log"')
        self.executable("id", 'case "$1" in -un) echo tester ;; -u) echo 501 ;; esac')
        self.executable("stat", r'''
case "$2" in
    %u) echo 0 ;;
    *) exec /usr/bin/stat "$@" ;;
esac''')
        self.executable("install", 'shift 4; exec /usr/bin/install "$@"')
        self.executable("sudo", r'''
echo "$*" >> "$LAB/log"
test "$1" = -n
test "$2" = "$LAB/usr/local/libexec/pectin-boot"
export TEST_UID=0
shift
exec "$@"''')
        self.executable("visudo", r'''
if [[ $1 == -cqf ]]; then exec /usr/sbin/visudo "$@"; fi
exec /usr/sbin/visudo "$1" -f "$LAB/sudoers"''')
        self.executable("diskutil", r'''
case "$*" in
    'info -plist /') cat "$LAB/root" ;;
    'info -plist disk7s4') cat "$LAB/store" ;;
    'list -plist physical') cat "$LAB/map" ;;
    'info -plist disk'*) cat "$LAB/$3" ;;
    'mount nobrowse disk'*|'unmount disk'*)
        echo "$*" >> "$LAB/log"
        case "$BEHAVIOR" in
            busy) exit 1 ;;
            stale) exit 0 ;;
            swap) cp "$LAB/changed" "$LAB/${!#}"; cp "$LAB/changed-map" "$LAB/map" ;;
            *) cp "$LAB/$1-${!#}" "$LAB/${!#}" ;;
        esac ;;
    *) exit 30 ;;
esac''')
        (self.base / "sudoers").write_text(f"@includedir {self.rule.parent}\n")
        self.log = self.base / "log"
        self.log.touch()
        self.plist("registry", [dict(PectinNVMode="persistent")])
        self.plist("root", dict(APFSPhysicalStores=[dict(APFSPhysicalStore="disk7s4")], VolumeUUID=ROOT))
        self.plist("store", dict(ParentWholeDisk="disk7", Content="Apple_APFS"))
        self.primary = self.drive("disk7")
        self.entry = self.primary["Partitions"][1]
        self.map([self.entry])
        self.volume = self.read("disk7s3")
        self.mounted = self.read("mount-disk7s3")
        self.plist("changed", dict(self.mounted, VolumeUUID=ROOT))
        replacement = dict(self.primary, Partitions=[dict(self.entry, VolumeUUID=ROOT)])
        self.plist("changed-map", dict(AllDisksAndPartitions=[replacement]))

    def drive(self, name, bus="USB", mount_path="/Volumes/BOOT"):
        # Deliberately reuse both UUIDs, as with cloned test drives.
        device = name + "s3"
        entry = dict(Content="EFI", DeviceIdentifier=device, DiskUUID=PART,
                     VolumeUUID=FAT, VolumeName="BOOT")
        volume = dict(entry, ParentWholeDisk=name, FilesystemType="msdos",
                      FilesystemName="MS-DOS FAT32", MountPoint="", WritableVolume=False)
        self.plist(device, volume)
        self.plist("unmount-" + device, volume)
        self.plist("mount-" + device, dict(volume, MountPoint=mount_path, WritableVolume=True))
        self.plist(name, dict(VirtualOrPhysical="Physical", Content="GUID_partition_scheme",
                              DeviceIdentifier=name, MediaName="Drive " + name,
                              BusProtocol=bus, TotalSize=500107862016))
        return dict(DeviceIdentifier=name, Content="GUID_partition_scheme",
                    Partitions=[dict(Content="EFI"), entry])

    def executable(self, name, text):
        path = self.base / name
        path.write_text(text if text.startswith("#!") else "#!/bin/bash\nset -eu\n" + text)
        path.chmod(0o755)

    def plist(self, name, data):
        (self.base / name).write_bytes(plistlib.dumps(data))

    def read(self, name):
        return plistlib.loads((self.base / name).read_bytes())

    def map(self, entries):
        self.plist("map", dict(AllDisksAndPartitions=[dict(self.primary, Partitions=entries)]))

    def call(self, cmd, *args, ok=True, behavior="normal", admin=False):
        env = dict(PATH="/usr/bin:/bin", LAB=str(self.base),
                   BEHAVIOR=behavior, TEST_UID="0" if admin else "501")
        result = subprocess.run([self.base / cmd, *args], env=env, text=True,
                                capture_output=True, timeout=15)
        self.assertEqual(result.returncode == 0, ok, result)
        return result.stdout

    def install(self):
        self.call("setup.sh", "install", "tester", admin=True)

    def test_status_without_setup(self):
        result = self.call("pectin-boot", "status")
        for token in ("disk7s3", PART, FAT, "Unmounted"):
            self.assertIn(token, result)
        self.call("pectin-boot", "mount", ok=False)
        self.assertFalse(self.log.read_text())

    def test_lifecycle_and_exact_grant(self):
        self.install()
        self.assertEqual(self.rule.read_text().splitlines()[1:],
                         [f"tester ALL=(root) NOPASSWD: {self.helper} ^(mount|unmount)( disk[0-9]+(s[0-9]+)?)?$"])
        self.assertEqual(self.rule.stat().st_mode & 0o777, 0o440)
        self.assertFalse(self.config.exists())
        self.call("setup.sh", "install", "tester", admin=True, ok=False)
        for action in ("mount", "unmount"):
            for _ in range(2):
                self.call(self.cli, action)
        lines = self.log.read_text().splitlines()
        self.assertEqual([x for x in lines if not x.startswith("-n ")],
                         ["mount nobrowse disk7s3", "sync", "unmount disk7s3"])
        self.call("setup.sh", "uninstall", admin=True)
        self.assert_clean()

    def assert_clean(self):
        for path in (self.rule, self.cli, self.helper, self.config):
            self.assertFalse(os.path.lexists(path), path)
        self.assertEqual(list(self.config.parent.glob(".pectin-boot.*")), [])

    def test_failed_setup(self):
        (self.base / "sudoers").write_text("# No includes\n")
        self.call("setup.sh", "install", "tester", admin=True, ok=False)
        self.assert_clean()

    def test_setup_is_explicit(self):
        for args in ((), ("install",), ("install", "tester", "other")):
            self.call("setup.sh", *args, admin=True, ok=False)
        self.call("setup.sh", "install", "tester", ok=False)
        self.assert_clean()

    def test_untrusted_setup_inputs(self):
        for user in ("root", "ALL", "tester,other", "unknown", "tester\nother"):
            self.call("setup.sh", "install", user, admin=True, ok=False)
        self.helper.parent.chmod(0o777)
        self.call("setup.sh", "install", "tester", admin=True, ok=False)
        self.assert_clean()

    def test_command_restrictions(self):
        self.install()
        for args in ((), ("mount", ""), ("mount", "disk7", "disk8"), ("unmount", "force"),
                     ("mount", "disk7 -force"), ("mount", "/dev/disk7"), ("list", "disk7"),
                     ("unmount", "disk7s"), ("mount", "-all"), ("reboot",)):
            self.call(self.cli, *args, ok=False)
        self.assertFalse(self.log.read_text())

    def test_wrong_identity_or_ambiguous(self):
        self.install()
        for changes in (dict(ParentWholeDisk="disk3"), dict(VolumeName="EFI"),
                        dict(FilesystemType="exfat"), dict(Content="Microsoft Basic Data"),
                        dict(VolumeUUID=ROOT), dict(DiskUUID=ROOT), dict(DeviceIdentifier="disk7s1")):
            self.plist("disk7s3", dict(self.volume, **changes))
            self.call(self.helper, "mount", admin=True, ok=False)
        self.plist("disk7s3", self.volume)
        for entries in ([], [self.entry, self.entry], [dict(self.entry, VolumeName="OTHER")]):
            self.map(entries)
            self.call(self.helper, "mount", admin=True, ok=False)
        self.map([self.entry])
        self.plist("disk7", dict(self.read("disk7"), VirtualOrPhysical="Virtual"))
        self.call(self.helper, "mount", admin=True, ok=False)
        self.assertFalse(self.log.read_text())

    def test_wrong_platform_and_multiple_stores(self):
        self.plist("root", dict(APFSPhysicalStores=[{}, {}]))
        self.call("pectin-boot", "status", ok=False)
        self.call("pectin-boot", "status", "disk7")
        self.plist("registry", [])
        self.call("setup.sh", "install", "tester", admin=True, ok=False)
        self.assert_clean()

    def test_failed_or_stale_mounts(self):
        self.install()
        for behavior in ("stale", "busy", "swap"):
            self.plist("disk7s3", self.volume)
            self.call(self.cli, "mount", behavior=behavior, ok=False)
        self.plist("disk7s3", dict(self.mounted, WritableVolume=False))
        self.call(self.cli, "mount", ok=False)
        self.plist("disk7s3", self.mounted)
        for behavior in ("busy", "stale"):
            self.call(self.cli, "unmount", behavior=behavior, ok=False)
        self.assertNotIn("force", self.log.read_text())

    def test_ten_drives_including_clones(self):
        self.install()
        drives = [self.drive(f"disk{i}", "PCI-Express" if i % 2 else "USB", "/Volumes/BOOT 1")
                  for i in range(2, 12)]
        self.plist("map", dict(AllDisksAndPartitions=drives))
        self.plist("disk7s3", self.mounted)
        listing = self.call(self.cli, "list")
        for i in range(2, 12):
            self.assertIn(f"disk{i}s3", listing)
        self.assertIn("disk7s3", self.call(self.cli, "status"))
        self.assertIn("/Volumes/BOOT 1", self.call(self.cli, "mount", "disk11"))
        self.assertIn("Unmounted", self.call(self.cli, "unmount", "disk11s3"))
        self.assertEqual(self.read("disk7s3"), self.mounted)
        self.assertEqual([x for x in self.log.read_text().splitlines() if not x.startswith("-n ")],
                         ["mount nobrowse disk11s3", "sync", "unmount disk11s3"])

    def test_listing_ignores_ineligible_volumes(self):
        wrong = self.drive("disk8")
        self.plist("disk8s3", dict(self.read("disk8s3"), FilesystemType="exfat"))
        raw = dict(DeviceIdentifier="disk5", Content="", VolumeName="Untitled")
        self.plist("map", dict(AllDisksAndPartitions=[raw, wrong, self.primary]))
        listing = self.call("pectin-boot", "list")
        self.assertIn("disk7s3", listing)
        self.assertNotIn("disk8s3", listing)
        self.assertNotIn("disk5", listing)
        self.assertFalse(self.log.read_text())

    def test_no_automatic_substitution(self):
        self.plist("map", dict(AllDisksAndPartitions=[self.drive("disk8")]))
        self.install()
        self.call(self.helper, "mount", admin=True, ok=False)
        self.call(self.helper, "mount", "disk9", admin=True, ok=False)
        self.call(self.helper, "unmount", "disk8s2", admin=True, ok=False)
        self.assertFalse(self.log.read_text())
        self.call(self.cli, "mount", "disk8")

    def test_pick_partition_on_ambiguous_disk(self):
        other = dict(self.entry, DeviceIdentifier="disk7s5")
        self.plist("disk7s5", dict(self.volume, DeviceIdentifier="disk7s5"))
        self.map([self.entry, other])
        self.call("pectin-boot", "status", "disk7", ok=False)
        self.assertIn("disk7s3", self.call("pectin-boot", "status", "disk7s3"))
        self.assertIn("disk7s5", self.call("pectin-boot", "status", "disk7s5"))


if __name__ == "__main__":
    unittest.main()
