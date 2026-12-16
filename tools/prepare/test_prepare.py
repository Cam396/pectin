import io
import json
import progress
from pathlib import Path
import plistlib
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch
from uuid import uuid4, UUID
from zlib import crc32

import apfs
import layout
import prepare
import restore


class Tests(unittest.TestCase):
    def test_prebuilt_runtime_requires_license_resource(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            boot = root / "BOOT"
            boot.mkdir()
            (boot / "config.txt").write_bytes((prepare.ROOT / "config/universal.txt").read_bytes())
            for name in ("armstub8-2712.bin", "bcm2712-rpi-500.dtb", "bcm2712-rpi-5-b.dtb",
                         "bcm2712d0-rpi-5-b.dtb", "bcm2712-rpi-cm5-cm5io.dtb", "bcm2712-rpi-cm5l-cm5io.dtb"):
                (boot / name).write_bytes(b"fixture")
            (root / "installer.json").write_text(json.dumps(prepare.receipt(root, "26B131")))
            with self.assertRaisesRegex(ValueError, "Missing or outdated notices"):
                prepare.verify(root, "26B131")

    def test_stream_progress(self):
        data = bytes((4 << 20) + 1)
        out = io.BytesIO()
        with patch("progress.display") as display, patch("progress.time.monotonic", side_effect=[0, 12, 13]):
            progress.stream("Extracting", io.BytesIO(data), len(data), out.write)
        self.assertEqual(out.getvalue(), data)
        self.assertIn("ETA", display.call_args_list[1].args[0])
        self.assertIn("100%", display.call_args.args[0])
        with patch("progress.display"), self.assertRaises(ValueError):
            progress.stream("Extracting", io.BytesIO(b"short"), 100, out.write)

    def test_map(self):
        for size in (32_000_000_000, 123_060_879_360, 64 << 30, 512_110_190_592, 4_000_000_000_000):
            root = uuid4()
            start, end, parts = layout.partition_map(size, root)
            self.assertEqual(start[510:512], b"\x55\xaa")
            self.assertEqual(start[1024:], end[:-512])
            for head in [start[512:1024], end[-512:]]:
                self.assertEqual(head[:8], b"EFI PART")
                crc = struct.unpack_from("<I", head, 16)[0]
                head[16:20] = bytes(4)
                self.assertEqual(crc, crc32(head[:92]))
                self.assertEqual(crc32(start[1024:]), struct.unpack_from("<I", head, 88)[0])
            self.assertEqual([p[0] for p in parts], [layout.STORE, layout.EFI, layout.APFS, layout.ISC])
            self.assertEqual(UUID(bytes_le=bytes(start[1296:1312])), root)
            self.assertEqual(UUID(bytes_le=bytes(start[1424:1440])), parts[3][4])
            self.assertTrue(all(p[2] % 4096 == 0 and p[2] < p[3] for p in parts))
            self.assertTrue(all(a[3] == b[2] for a, b in zip(parts[:3], parts[1:4])))
            self.assertEqual(parts[3][3] - parts[3][2], 2 << 30)
            self.assertEqual(UUID(bytes_le=bytes(start[1408:1424])), UUID(layout.ISC))
            last_usable = struct.unpack_from("<Q", start, 512 + 48)[0]
            self.assertEqual((last_usable + 1) * 512, size - len(end))
            gap = size - len(end) - parts[-1][3]
            self.assertGreaterEqual(gap, 0)
            self.assertLess(gap, 1 << 20)
        for bad in [4 << 30, (40 << 30) + 1]:
            with self.assertRaises(ValueError):
                layout.partition_map(bad, uuid4())

    def test_reject_wrong_media(self):
        with self.assertRaises(ValueError):
            restore.identity(b"untrusted", "26B131")
        with self.assertRaises(ValueError):
            restore.payload(b"wrong", b"rdsk")

    def test_universal_boot_settings(self):
        config = prepare.ROOT / "config"
        profile = (config / "universal.txt").read_bytes()
        self.assertEqual([line for line in profile.splitlines() if line.startswith(b"kernel=")],
                         [b"kernel=kernel_2712.img"])
        self.assertNotIn(b"setup.img", profile)
        self.assertNotIn(b"initramfs", profile)
        for model, specific in [("pi5-usb", "[board-type=0x17]"),
                                ("pi500", "[pi500]"), ("cm5-nvme", "[cm5]")]:
            expected = (config / (model + ".txt")).read_text()
            active, lines = True, []
            for line in profile.decode().splitlines():
                if line.startswith("["):
                    self.assertIn(line, ["[all]", "[board-type=0x17]", "[pi500]", "[cm5]"])
                    active = line in ("[all]", specific)
                elif line and not line.startswith("#") and active:
                    lines.append(line)
            # Keep the DT's UART10 console, even without a debug cable.
            self.assertIn("uart_2ndstage=1", lines)
            self.assertNotIn("enable_uart=1", lines)
            self.assertNotIn("enable_rp1_uart=1", lines)
            self.assertFalse(any("uart0_console" in line for line in lines))
            self.assertEqual("dtparam=uart0=on,i2c_arm=on,spi=on" in lines, model == "pi5-usb")
            for setting in ("dtparam=pciex1", "pciex1_reset=0"):
                self.assertEqual(lines.count(setting), int(model != "pi5-usb"))
            self.assertEqual(lines, [x for x in expected.splitlines() if x and x != "[all]"],
                             model)

    def test_reject_old_or_disk_specific_runtime(self):
        with tempfile.TemporaryDirectory() as d:
            runtime = Path(d)
            boot = runtime / "BOOT"
            boot.mkdir()
            (boot / "config.txt").write_bytes((prepare.ROOT / "config/universal.txt").read_bytes())
            receipt = prepare.receipt(runtime, "26B131")
            self.assertEqual(receipt["format"], 4)
            previous = dict(receipt, format=3)
            (runtime / "installer.json").write_text(json.dumps(previous))
            with self.assertRaisesRegex(ValueError, "Rebuild"):
                prepare.verify(runtime, "26B131")
            (runtime / "installer.json").write_text(json.dumps(dict(receipt, board="pi500")))
            with self.assertRaisesRegex(ValueError, "universal installer"):
                prepare.verify(runtime, "26B131")
            (boot / "cmdline.txt").write_text("root=PARTUUID=" + str(uuid4()))
            (runtime / "installer.json").write_text(json.dumps(prepare.receipt(runtime, "26B131")))
            with self.assertRaisesRegex(ValueError, "particular disk"):
                prepare.verify(runtime, "26B131")

    def test_volume_group_on_reattached_clone(self):
        size = 252836839424
        group = str(uuid4())
        uuids = {role: str(uuid4()) for role in ("System", "Preboot", "VM", "Data")}

        def verify(ref, expected=None, **data_overrides):
            volumes = [dict(DeviceIdentifier=f"{ref}s{i}", Roles=[role], APFSVolumeUUID=uid)
                       for i, (role, uid) in enumerate(uuids.items(), 1)]
            item = dict(ContainerReference=ref, CapacityCeiling=size, Volumes=volumes)

            def disk(command, option, device):
                # listVolumeGroups can mix disk19's members into disk21's report.
                self.assertEqual((command, option), ("info", "-plist"))
                self.assertIn(device, (ref + "s1", ref + "s4"))
                role = "System" if device == ref + "s1" else "Data"
                info = dict(DeviceIdentifier=device, APFSContainerReference=ref,
                            DiskUUID=uuids[role], APFSVolumeGroupID=group)
                if role == "Data":
                    info.update(data_overrides)
                return plistlib.dumps(info)

            with patch.object(apfs, "disk", side_effect=disk):
                return apfs.check_group(item, size, expected)

        _, identity = verify("disk20")
        volumes, reopened = verify("disk21", identity)
        self.assertEqual(reopened, identity)
        self.assertEqual([v["DeviceIdentifier"] for v in volumes], ["disk21s1", "disk21s4", "disk21s2"])
        for field, value in [("APFSContainerReference", "disk19"), ("DeviceIdentifier", "disk19s4"),
                             ("DiskUUID", str(uuid4())), ("APFSVolumeGroupID", str(uuid4())),
                             ("APFSVolumeGroupID", ""), ("APFSVolumeGroupID", str(UUID(int=0)))]:
            with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                verify("disk21", identity, **{field: value})
        uuids["Data"] = str(uuid4())
        with self.assertRaisesRegex(ValueError, "changed after installation"):
            verify("disk21", identity)

    def test_detached_role_change(self):
        with tempfile.TemporaryDirectory() as d:
            image = Path(d) / "isc.raw"
            header, block = bytearray(4096), bytearray(4096)
            struct.pack_into("<4sI", header, 32, b"NXSB", 4096)
            uid = uuid4()
            block[32:36] = b"APSB"
            block[0xf0:0x100] = uid.bytes
            block[0x2c0:0x2c5] = b"xART" + bytes(1)
            block[:8] = apfs.checksum(block)
            damaged = bytearray(block)
            damaged[200] ^= 1
            image.write_bytes(header + block + damaged)
            for identity in (uid, uuid4()):
                with self.assertRaises(ValueError):
                    apfs.assign_xart(image, identity)
                self.assertEqual(image.read_bytes(), header + block + damaged)
            image.write_bytes(header + block * 2)
            apfs.assign_xart(image, uid)
            for offset in (4096, 8192):
                updated = image.read_bytes()[offset:offset+4096]
                self.assertEqual(struct.unpack_from("<H", updated, 0x3c4)[0], 256)
                self.assertEqual(updated[:8], apfs.checksum(updated))

    def test_sparse_plan(self):
        with tempfile.TemporaryDirectory() as d:
            image = Path(d) / "store.raw"
            with image.open("wb") as file:
                file.write(b"A" * 4096)
                file.seek(64 << 20)
                file.write(b"B" * 4096)
                file.truncate(128 << 20)
            ranges = list(apfs.extents(image, 512))
            self.assertEqual(len(ranges), 2)
            for entry in ranges:
                self.assertEqual(entry["sourceSize"], 128 << 20)
                self.assertEqual(entry["offset"], 512 + entry["skip"])
            self.assertLess(sum(r["length"] for r in ranges), 48 << 20)

    def test_account(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "user"
            for bad in ["root", "../other", "x;echo", ""]:
                with self.assertRaises(ValueError):
                    layout.account(bad, path)
            with patch("getpass.getpass", return_value="sample hidden password"):
                layout.account("testuser", path)
            self.assertNotIn(b"sample hidden password", path.read_bytes())
            user = plistlib.loads(path.read_bytes())
            self.assertEqual(user["home"], ["/Users/testuser"])
            self.assertIn("SALTED-SHA512-PBKDF2", plistlib.loads(user["ShadowHashData"][0]))

    def test_login_password_format(self):
        encode = layout.automatic_login_password
        self.assertEqual(encode("abc"), bytes.fromhex("1ceb3123d2bcddeaa3b91f7d"))
        self.assertEqual(len(encode("é" * 6)), 24)
        with self.assertRaises(ValueError):
            encode("abc\0def")

    def test_mac_account_options(self):
        source = Path(__file__).with_name("install.sh").read_text()
        section = source[source.index("login=$data/Library/Preferences/"):]
        # Exercise the actual Mac script and plutil on a disposable Data tree.
        script = "notice() { :; }\nchown() { :; }\n" + "data=Data\n" + section
        for user, auto, ssh in [(False, False, False), (False, False, True),
                                (True, False, False), (True, False, True),
                                (True, True, False), (True, True, True)]:
            with self.subTest(user=user, auto=auto, ssh=ssh), tempfile.TemporaryDirectory() as d:
                stage = Path(d)
                data = stage / "Data"
                db = data / "private/var/db"
                records = db / "dslocal/nodes/Default"
                login = data / "Library/Preferences/com.apple.loginwindow.plist"
                overrides = db / "com.apple.xpc.launchd/disabled.plist"
                for folder in [login.parent, overrides.parent, data / "private/etc", data / "Users",
                               records / "users", records / "groups", data / "Library/User Template/Non_localized"]:
                    folder.mkdir(parents=True)
                if user:
                    for group in ("admin", "staff"):
                        (records / "groups" / (group + ".plist")).write_bytes(plistlib.dumps({"users": ["root"]}))
                    with patch("getpass.getpass", return_value="sample hidden password"):
                        layout.account("testuser", stage / "account.plist", auto_login=auto)
                if ssh:
                    (stage / "enable-ssh").touch()
                if user and ssh:
                    overrides.write_bytes(plistlib.dumps({"example.other": True}))
                if ssh:
                    login.write_bytes(plistlib.dumps({"GuestEnabled": False, "SHOWFULLNAME": False}))
                self.assertEqual((stage / "kcpassword").exists(), auto)
                subprocess.run(["/bin/sh", "-eu", "-c", script], cwd=stage, check=True)
                self.assertEqual((db / ".AppleSetupDone").exists(), user)
                prefs = plistlib.loads(login.read_bytes())
                self.assertIs(prefs["SHOWFULLNAME"], True)
                self.assertEqual(login.stat().st_mode & 0o777, 0o644)
                if ssh:
                    self.assertIs(prefs["GuestEnabled"], False)
                self.assertEqual(overrides.exists(), ssh)
                key = data / "private/etc/kcpassword"
                self.assertEqual(key.exists(), auto)
                if auto:
                    self.assertEqual(prefs["autoLoginUser"], "testuser")
                    self.assertEqual(prefs["autoLoginUserUID"], 501)
                    self.assertEqual(key.stat().st_mode & 0o777, 0o600)
                    self.assertEqual(key.read_bytes(), layout.automatic_login_password("sample hidden password"))
                else:
                    self.assertNotIn("autoLoginUser", prefs)
                    self.assertNotIn("autoLoginUserUID", prefs)
                if ssh:
                    expected = {"com.openssh.sshd": False}
                    if user:
                        expected["example.other"] = True
                    self.assertEqual(plistlib.loads(overrides.read_bytes()), expected)

    def test_no_historical_programs_in_profile(self):
        profile = json.loads(Path(__file__).with_name("26B131.json").read_text())
        self.assertNotIn("records", profile)
        self.assertNotIn("amfi", profile["arguments"])


if __name__ == "__main__":
    unittest.main()
