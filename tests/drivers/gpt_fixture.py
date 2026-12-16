"""In-memory GPT headers for the simulated persistent store tests."""
import struct
import uuid
import zlib

SECTOR = 512
T_APFS = "7C3457EF-0000-11AA-AA11-00306543ECAC"


def gpt_blobs(total: int, parts):
    entries = bytearray(128 * 128)
    for idx, name, typ, start, count, _ in parts:
        e = (idx - 1) * 128
        entries[e:e + 16] = uuid.UUID(typ).bytes_le
        entries[e + 16:e + 32] = uuid.uuid4().bytes_le
        struct.pack_into("<QQQ", entries, e + 32, start, start + count - 1, 0)
        entries[e + 56:e + 56 + 72] = name.encode("utf-16-le").ljust(72, b"\0")
    ent_crc = zlib.crc32(entries)
    disk_guid = uuid.uuid4().bytes_le

    def header(cur: int, other: int, ent_lba: int) -> bytes:
        h = bytearray(SECTOR)
        struct.pack_into("<8sIIIIQQQQ16sQIII", h, 0, b"EFI PART", 0x00010000, 92, 0, 0,
                         cur, other, 34, total - 34, disk_guid, ent_lba, 128, 128, ent_crc)
        struct.pack_into("<I", h, 16, zlib.crc32(h[:92]))
        return bytes(h)

    mbr = bytearray(SECTOR)
    struct.pack_into("<B3sB3sII", mbr, 446, 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1, min(total - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xaa"
    head = bytes(mbr) + header(1, total - 1, 2) + bytes(entries)  # LBA 0..33
    tail = bytes(entries) + header(total - 1, 1, total - 33)  # LBA total-33..total-1
    return head, tail
