"""Apple DeviceTree (ADT) model for the image packer.

  dt = DeviceTree(blob)
  dt.nodes[path]    -> {prop_name: Property}   (insertion ordered)
  dt.children[path] -> [child_path, ...]
  dt.resolve_placeholders(), dt.set/put/set_u32/put_u64, dt.serialize()

Paths are "/device-tree", "/device-tree/chosen", ... built from each
node's "name" property. Format: node = u32 nprops, u32 nchildren, props,
children; prop = char name[32], u32 size (bit 31 = placeholder), value
padded to 4 bytes.
"""
from __future__ import annotations

import struct

PLACEHOLDER = 0x80000000


class Property:
    __slots__ = ("name", "value", "placeholder")

    def __init__(self, name: str, value: bytes, placeholder: bool = False):
        self.name = name
        self.value = bytes(value)
        self.placeholder = placeholder

    def __repr__(self) -> str:
        return f"Property({self.name!r}, {self.value[:32]!r}{'...' if len(self.value) > 32 else ''})"


class DeviceTree:
    def __init__(self, blob: bytes):
        self.nodes: dict[str, dict[str, Property]] = {}
        self.children: dict[str, list[str]] = {}
        self.root, end = self._parse(blob, 0, "")
        if end != len(blob):
            # trailing padding is allowed but must be zero
            assert not any(blob[end:]), f"trailing data after device tree at {end:#x}"

    # -- parsing / serialising -------------------------------------------------
    def _parse(self, buf: bytes, off: int, parent: str) -> tuple[str, int]:
        nprops, nchildren = struct.unpack_from("<II", buf, off)
        off += 8
        props: dict[str, Property] = {}
        for _ in range(nprops):
            name = buf[off:off + 32].split(b"\0")[0].decode()
            size, = struct.unpack_from("<I", buf, off + 32)
            ln = size & 0x7FFFFFFF
            props[name] = Property(name, buf[off + 36:off + 36 + ln], bool(size & PLACEHOLDER))
            off += 36 + ((ln + 3) & ~3)
        nm = props["name"].value.split(b"\0")[0].decode() if "name" in props else "?"
        path = f"{parent}/{nm}"
        base, n = path, 1
        while path in self.nodes:  # keep duplicate sibling names distinct
            n += 1
            path = f"{base}#{n}"
        self.nodes[path] = props
        self.children[path] = []
        for _ in range(nchildren):
            child, off = self._parse(buf, off, path)
            self.children[path].append(child)
        return path, off

    def _ser(self, path: str, out: bytearray, locations: dict | None) -> None:
        props = self.nodes[path]
        kids = [c for c in self.children.get(path, []) if c in self.nodes]
        out += struct.pack("<II", len(props), len(kids))
        for name, p in props.items():
            nb = name.encode()
            assert len(nb) < 32, f"property name too long: {name}"
            out += nb.ljust(32, b"\0")
            out += struct.pack("<I", len(p.value) | (PLACEHOLDER if p.placeholder else 0))
            if locations is not None:
                locations[f"{path}/{name}"] = len(out), len(p.value)
            out += p.value + b"\0" * (-len(p.value) & 3)
        for c in kids:
            self._ser(c, out, locations)

    def serialize(self) -> bytes:
        out = bytearray()
        self._ser(self.root, out, None)
        return bytes(out)

    def serialize_indexed(self) -> tuple[bytes, dict[str, tuple[int, int]]]:
        """Return the tree and each property's byte offset and unpadded size."""
        out = bytearray()
        locations = {}
        self._ser(self.root, out, locations)
        return bytes(out), locations

    # -- iBoot-style placeholder resolution -----------------------------------
    def detach(self, path: str) -> bool:
        """Remove a subtree from both the serialization order and the path index."""
        if path not in self.nodes:
            return False
        parent = path.rpartition("/")[0]
        if not parent:
            raise ValueError("Cannot remove the tree root")
        self.children[parent].remove(path)
        pending = [path]
        while pending:
            current = pending.pop()
            pending.extend(self.children.pop(current, ()))
            del self.nodes[current]
        return True

    def resolve_placeholders(self) -> None:
        """Resolve like iBoot without syscfg/MAC sources: use the first
        `zeroes/N` alternative when one is given, otherwise drop the property."""
        for path, props in self.nodes.items():
            for name in [n for n, p in props.items() if p.placeholder]:
                spec = props[name].value.split(b"\0")[0].decode(errors="replace")
                val = None
                for alt in spec.split(","):
                    kind, _, arg = alt.partition("/")
                    if kind == "zeroes":
                        val = bytes(int(arg, 0))
                        break
                if val is None:
                    del props[name]
                else:
                    props[name] = Property(name, val)

    # -- property helpers ------------------------------------------------------
    def _node(self, path: str, create: bool) -> dict[str, Property]:
        if path in self.nodes:
            return self.nodes[path]
        if not create:
            raise KeyError(f"no device-tree node {path}")
        parent, _, leaf = path.rpartition("/")
        self._node(parent, True)
        self.nodes[path] = {"name": Property("name", leaf.encode() + b"\0")}
        self.children.setdefault(parent, []).append(path)
        self.children[path] = []
        return self.nodes[path]

    def get(self, path: str, name: str) -> bytes | None:
        p = self.nodes.get(path, {}).get(name)
        return p.value if p else None

    def set(self, path: str, name: str, value: bytes) -> None:
        """Set a property on an existing node (created if the node is missing)."""
        self._node(path, True)[name] = Property(name, value)

    def put(self, path: str, name: str, value: bytes) -> None:
        """Add or replace a property, creating the node if needed."""
        self._node(path, True)[name] = Property(name, value)

    def set_u32(self, path: str, name: str, v: int) -> None:
        self.set(path, name, struct.pack("<I", v))

    def put_u32(self, path: str, name: str, v: int) -> None:
        self.put(path, name, struct.pack("<I", v))

    def set_u64(self, path: str, name: str, v: int) -> None:
        self.set(path, name, struct.pack("<Q", v))

    def put_u64(self, path: str, name: str, v: int) -> None:
        self.put(path, name, struct.pack("<Q", v))
