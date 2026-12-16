import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

from graphics.metal.notices import PROJECT, RESOURCE, runtime_notices, verify_notices


class NoticeTests(unittest.TestCase):
    def test_includes_every_notice(self):
        data = runtime_notices()
        for path in [PROJECT / "LICENSE", *(PROJECT / "third_party/licenses").glob("*.txt")]:
            with self.subTest(path=path):
                self.assertIn(path.read_bytes(), data)
        self.assertIn(b"Circuit Valley", data)
        self.assertIn(b"tinyVision.ai Inc.", data)

    def test_rejects_missing_or_stale_resource(self):
        with TemporaryDirectory() as directory:
            bundle = Path(directory)
            path = bundle / RESOURCE
            with self.assertRaises(ValueError):
                verify_notices(bundle)
            path.parent.mkdir(parents=True)
            path.write_bytes((PROJECT / "LICENSE").read_bytes())
            with self.assertRaises(ValueError):
                verify_notices(bundle)
            path.write_bytes(runtime_notices())
            verify_notices(bundle)
