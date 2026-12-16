from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "platform/device-tree"))
from appledt import DeviceTree


def node(name, children=0):
    return struct.pack("<II32sI4s", 1, children, b"name", 4, name)


class TreeLocationTests(unittest.TestCase):
    def test_detach_keeps_duplicate_sibling_and_removes_descendants(self):
        tree = DeviceTree(node(b"top", 2) + node(b"sub", 1) + node(b"leaf") + node(b"sub"))
        self.assertTrue(tree.detach("/top/sub"))
        self.assertFalse(tree.detach("/top/sub"))
        self.assertNotIn("/top/sub/leaf", tree.nodes)
        self.assertNotIn("/top/sub/leaf", tree.children)
        self.assertEqual(tree.children["/top"], ["/top/sub#2"])
        self.assertEqual(tree.serialize(), node(b"top", 1) + node(b"sub"))
        with self.assertRaises(ValueError):
            tree.detach("/top")

    def test_padding_and_duplicate_children(self):
        tree = DeviceTree(node(b"top", 2) + node(b"sub") * 2)
        tree.put("/top/sub", "data", b"first")
        tree.put("/top/sub#2", "data", b"two")
        data, locations = tree.serialize_indexed()
        start, size = locations["/top/sub#2/data"]
        extent = slice(start, start + size)
        self.assertEqual(data, tree.serialize())
        self.assertEqual(data[extent], b"two")
        self.assertEqual(extent.start % 4, 0)
        edited = bytearray(data)
        edited[extent] = b"new"
        again = DeviceTree(edited)
        self.assertEqual(again.get("/top/sub", "data"), b"first")
        self.assertEqual(again.get("/top/sub#2", "data"), b"new")

    def test_unreachable_property(self):
        tree = DeviceTree(node(b"top", 1) + node(b"sub"))
        tree.children[tree.root].clear()
        _, locations = tree.serialize_indexed()
        self.assertNotIn("/top/sub/name", locations)
