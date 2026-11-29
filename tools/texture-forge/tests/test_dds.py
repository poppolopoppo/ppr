import struct

import pytest

from forge.cook.dds import DXGI, DdsError, chain_levels, header, parse, payload_length


def test_legal_rectangular_chain():
    assert chain_levels(12, 4) == ((12, 4), (6, 2), (3, 1), (1, 1))


@pytest.mark.parametrize("role, dxgi", [("colour", 99), ("normal", 83), ("surface", 98)])
def test_header_has_canonical_fields(role, dxgi):
    assert DXGI[role] == dxgi
    data = header(dxgi, 12, 4)

    assert len(data) == 148
    assert data[:4] == b"DDS "
    assert struct.unpack_from("<7I", data, 4) == (124, 0xA1007, 4, 12, 48, 0, 4)
    assert data[32:76] == bytes(44)
    assert struct.unpack_from("<2I", data, 76) == (32, 4)
    assert data[84:88] == b"DX10"
    assert data[88:108] == bytes(20)
    assert struct.unpack_from("<5I", data, 108) == (0x401008, 0, 0, 0, 0)
    assert struct.unpack_from("<5I", data, 128) == (dxgi, 3, 0, 1, 0)
    info = parse(data + bytes(payload_length(12, 4)))
    assert (info.dxgi, info.width, info.height, info.mip_count) == (dxgi, 12, 4, 4)
    assert info.levels[-1] == (1, 1)


def test_tight_payload_lengths():
    assert payload_length(256, 256) == 87408
    assert payload_length(4, 4) == 48
    assert payload_length(12, 4) == 112


def test_rejects_self_consistent_short_chain():
    data = bytearray(header(98, 8, 8))
    struct.pack_into("<I", data, 28, 3)
    data.extend(bytes(64 + 16 + 16))  # Exactly 8x8, 4x4 and 2x2.
    with pytest.raises(DdsError, match="mip.*1x1"):
        parse(data)


@pytest.mark.parametrize("offset", [8, 20, 24, 76, 84, 108, 132, 136, 140, 144])
def test_rejects_noncanonical_fields(offset):
    data = bytearray(header(99, 4, 4) + bytes(48))
    data[offset] ^= 1
    with pytest.raises(DdsError):
        parse(data)


@pytest.mark.parametrize("size", [0, 127, 147, 195, 197])
def test_rejects_truncated_or_extra_bytes(size):
    data = header(99, 4, 4) + bytes(49)
    with pytest.raises(DdsError):
        parse(data[:size])


@pytest.mark.parametrize("width, height", [(0, 4), (4, -4), (6, 4), (4, 4.0)])
def test_rejects_invalid_base_extents(width, height):
    with pytest.raises(DdsError):
        header(98, width, height)
