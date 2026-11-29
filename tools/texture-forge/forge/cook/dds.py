"""Write and inspect Forge's canonical DX10 block-compressed DDS profile."""

import struct
from dataclasses import dataclass

DXGI = {"colour": 99, "normal": 83, "surface": 98}
HEADER_SIZE = 148
_UINT32_MAX = (1 << 32) - 1


class DdsError(ValueError):
    """The extent, format, header, or payload violates the Forge wire profile."""


@dataclass(frozen=True)
class DdsInfo:
    dxgi: int
    width: int
    height: int
    levels: tuple[tuple[int, int], ...]
    payload_length: int

    @property
    def mip_count(self) -> int:
        return len(self.levels)


def chain_levels(width: int, height: int) -> tuple[tuple[int, int], ...]:
    """Return the logical, unpadded mip extents through 1x1."""
    if any(type(side) is not int or not 0 < side <= _UINT32_MAX for side in (width, height)):
        raise DdsError("DDS extents must be positive 32-bit integers")

    count = max(width, height).bit_length()
    return tuple((max(1, width >> mip), max(1, height >> mip)) for mip in range(count))


def _slice_bytes(width: int, height: int) -> int:
    return ((width + 3) // 4) * ((height + 3) // 4) * 16


def _wire_levels(width: int, height: int) -> tuple[tuple[int, int], ...]:
    levels = chain_levels(width, height)
    if width % 4 or height % 4:
        raise DdsError("DDS base extents must be multiples of 4")
    if _slice_bytes(width, height) > _UINT32_MAX:
        raise DdsError("DDS level-zero slice exceeds its 32-bit header field")
    return levels


def payload_length(width: int, height: int) -> int:
    return sum(_slice_bytes(w, h) for w, h in _wire_levels(width, height))


def header(dxgi: int, width: int, height: int) -> bytes:
    if type(dxgi) is not int or dxgi not in DXGI.values():
        raise DdsError(f"unsupported Forge DXGI format: {dxgi!r}")
    levels = _wire_levels(width, height)

    main = struct.pack("<7I", 124, 0x000A1007, height, width, _slice_bytes(width, height), 0, len(levels))
    pixel_format = struct.pack("<II4s5I", 32, 0x4, b"DX10", 0, 0, 0, 0, 0)
    caps = struct.pack("<5I", 0x00401008, 0, 0, 0, 0)
    dx10 = struct.pack("<5I", dxgi, 3, 0, 1, 0)
    return b"DDS " + main + bytes(44) + pixel_format + caps + dx10


def parse(data: bytes | bytearray | memoryview) -> DdsInfo:
    if len(data) < HEADER_SIZE:
        raise DdsError("truncated DDS header")
    if data[:4] != b"DDS " or data[84:88] != b"DX10":
        raise DdsError("expected a DX10 DDS")

    height, width = struct.unpack_from("<2I", data, 12)
    mip_count, = struct.unpack_from("<I", data, 28)
    dxgi, = struct.unpack_from("<I", data, 128)
    levels = _wire_levels(width, height)
    if mip_count != len(levels):
        raise DdsError("DDS mip chain must contain exactly the levels through 1x1")
    if data[:HEADER_SIZE] != header(dxgi, width, height):
        raise DdsError("noncanonical Forge DDS header")

    size = sum(_slice_bytes(w, h) for w, h in levels)
    if len(data) != HEADER_SIZE + size:
        raise DdsError(f"DDS payload length does not match the complete chain ({size} bytes expected)")
    return DdsInfo(dxgi, width, height, levels, size)
