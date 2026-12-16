"""Mach-O fileset layout and fixed-width instruction processing."""
from struct import Struct

# macOS SDK mach-o/loader.h and mach/machine.h. Only the outer fileset matters.
HEADER = Struct("<8I")
COMMAND = Struct("<II")
SEGMENT = Struct("<II16sQQQQiiII")
SECTION_SIZE = 80
MH_MAGIC_64, MH_FILESET, LC_SEGMENT_64 = 0xFEEDFACF, 12, 0x19
ARM64, ARM64E, SUBTYPE_FLAGS = 0x0100000C, 2, 0xFF000000
READ_EXECUTE = 5


def executable_span(source):
    """Return the sole file-backed __TEXT_EXEC range in an arm64e fileset."""
    if len(source) < HEADER.size:
        raise ValueError("Truncated Mach-O header")
    magic, cpu, subtype, kind, count, table_bytes, _, _ = HEADER.unpack_from(source)
    if (magic, cpu, subtype & ~SUBTYPE_FLAGS, kind) != (MH_MAGIC_64, ARM64, ARM64E, MH_FILESET):
        raise ValueError("Expected a little-endian arm64e fileset")

    cursor = HEADER.size
    limit = cursor + table_bytes
    if limit > len(source) or count > table_bytes // COMMAND.size:
        raise ValueError("Invalid load command table")
    span = None
    for _ in range(count):
        if cursor + COMMAND.size > limit:
            raise ValueError("Truncated load command")
        command, length = COMMAND.unpack_from(source, cursor)
        if length < COMMAND.size or length % 8 or cursor + length > limit:
            raise ValueError("Invalid load command length")
        if command == LC_SEGMENT_64:
            if length < SEGMENT.size:
                raise ValueError("Truncated segment command")
            _, _, name, _, vm_size, start, size, _, protection, sections, _ = SEGMENT.unpack_from(source, cursor)
            if length != SEGMENT.size + sections * SECTION_SIZE:
                raise ValueError("Segment section count disagrees with command length")
            if name.rstrip(b"\0") == b"__TEXT_EXEC":
                if span is not None:
                    raise ValueError("Duplicate __TEXT_EXEC")
                if protection != READ_EXECUTE or start < limit or start % 4 or size % 4:
                    raise ValueError("Invalid __TEXT_EXEC layout")
                if not 0 < size <= vm_size or start + size > len(source):
                    raise ValueError("Invalid __TEXT_EXEC extent")
                span = slice(start, start + size)
        cursor += length
    if cursor != limit or span is None:
        raise ValueError("Incomplete load command table or missing __TEXT_EXEC")
    return span


def check_translation(source, result):
    """Bound the translator's writes using only the original image as authority."""
    if len(source) != len(result):
        raise ValueError("Translation changed the kernel file size")
    span = executable_span(source)
    with memoryview(source) as before, memoryview(result) as after:
        if before[:span.start] != after[:span.start] or before[span.stop:] != after[span.stop:]:
            raise ValueError("Translation changed bytes outside __TEXT_EXEC")
        if before[span] == after[span]:
            raise ValueError("Expected instruction changes in the 26B131 kernel")


def map_instructions(image, convert):
    """Supply a single immutable executable range and commit only a full result."""
    region = executable_span(image)
    source = bytes(image[region])
    converted = convert(source)
    if len(converted) != len(source):
        raise ValueError(f"Expected {len(source)} instruction bytes, received {len(converted)}")
    image[region] = converted
