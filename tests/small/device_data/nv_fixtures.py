# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic nv input fixtures."""

from __future__ import annotations

import struct

from fplinux_cli.device_data.formats import nv_checksum

FIXED_RECORD_SIZES = {401: 8, 402: 176, 404: 252}


def nv1(records: tuple[tuple[int, bytes], ...], generation: int = 0x12345678) -> bytes:
    """Serialize synthetic records according to the NV1 wire format."""
    parts = [struct.pack("<I", generation)]
    for identifier, payload in records:
        parts.extend(
            (
                struct.pack("<HH", identifier, len(payload)),
                payload,
                bytes(-len(payload) % 4),
            )
        )
    return b"".join(parts) + b"\xff\xff\xff\xff"


def fixed_records() -> dict[int, bytes]:
    """Use visibly synthetic values, independent of production's record registry."""
    return {401: b"A" * 8, 402: b"B" * 176, 404: b"C" * 252}


def running_nv() -> bytes:
    """Use literal checksums, independently calculated for the repeated-byte data.

    For example, eight 'A' bytes sum to 4 * 0x4141; the folded complement is
    0xfafa. No expected checksum is obtained from the production checksum code.
    """
    return b"".join(
        (
            b"\xff" * 128,
            struct.pack("<HHHHI", 0xFE65, 0xFAFA, 401, 8, 1) + b"A" * 8,
            struct.pack("<HHHHI", 0xFDBC, 0x3939, 402, 176, 1) + b"B" * 176,
            struct.pack("<HHHHI", 0xFD6E, 0xE4E4, 404, 252, 1) + b"C" * 252,
        )
    )


def radio_records() -> dict[int, bytes]:
    """Create synthetic version-two records with recognizable opaque payloads."""
    configuration = b"\x02" + b"C" * 615 + b"unused configuration tail".ljust(272, b"T")
    calibration = b"\x02\x01" + b"K" * 3290
    return {409: configuration, 417: calibration}


def _gf_powers() -> tuple[int, ...]:
    powers: list[int] = []
    value = 1
    for _ in range(63):
        powers.append(value)
        value <<= 1
        if value & 64:
            value ^= 0x43
    return tuple(powers)


_GF_POWERS = _gf_powers()
_PARITY_FOR_SYNDROME: dict[tuple[int, int], int] = {}
for _parity in range(4096):
    _first = _third = 0
    for _bit in range(12):
        if _parity & (1 << _bit):
            _first ^= _GF_POWERS[_bit]
            _third ^= _GF_POWERS[(_bit * 3) % 63]
    _PARITY_FOR_SYNDROME[(_first, _third)] = _parity


def _metadata_spare(generation: int, virtual_block: int, sector: int) -> bytes:
    """Encode one checked physical-sector address tag for the RunningNV volume."""
    packed = generation | (((virtual_block << 11) | sector) << 7)
    tag = packed.to_bytes(4, "little")
    spare = bytearray(b"\xff" * 32)
    spare[3] = tag[0]
    spare[25:28] = tag[1:4]
    data = int.from_bytes(tag, "big")
    first = third = 0
    for bit in range(32):
        if data & (1 << bit):
            first ^= _GF_POWERS[12 + bit]
            third ^= _GF_POWERS[((12 + bit) * 3) % 63]
    parity = _PARITY_FOR_SYNDROME[(first, third)]
    spare[1] = parity >> 4
    spare[2] = (parity & 0xF) << 4
    return bytes(spare)


def indexed_running_nv(
    records: dict[int, bytes],
    *,
    size_bytes: int = 48 * 131072,
    page_bytes: int = 2112,
    virtual_blocks: int = 40,
) -> bytes:
    """Build a minimal tagged RunningNV volume with agreeing primary/backup indices."""
    if not records:
        message = "indexed RunningNV requires at least one record"
        raise ValueError(message)
    if size_bytes % 131072:
        message = "indexed RunningNV extent must contain complete erase blocks"
        raise ValueError(message)
    minimum = min(records)
    maximum = max(records)
    record_count = maximum - minimum + 1
    index_bytes = 16
    sector_bytes = 1024
    sector_count = virtual_blocks * 126
    index_sectors = (record_count * index_bytes + sector_bytes - 1) // sector_bytes
    primary = 2
    backup = primary + index_sectors
    data_start = (backup + index_sectors) * sector_bytes
    pages = size_bytes // 2048
    raw = bytearray(b"\xff" * (pages * page_bytes))

    def put_main(page: int, half: int, payload: bytes) -> None:
        position = page * page_bytes + half * sector_bytes
        raw[position : position + len(payload)] = payload
        tag = _metadata_spare(1, 0, (page - 1) * 2 + half)
        spare = page * page_bytes + 2048 + half * 32
        raw[spare : spare + 32] = tag

    def put_logical(address: int, payload: bytes) -> None:
        cursor = address
        offset = 0
        while offset < len(payload):
            sector = cursor // sector_bytes
            column = cursor % sector_bytes
            if sector >= 126:
                message = "synthetic RunningNV record does not fit one virtual block"
                raise ValueError(message)
            count = min(sector_bytes - column, len(payload) - offset)
            page = 1 + sector // 2
            half = sector % 2
            # Preserve any existing bytes in the other half of the same sector.
            existing = bytearray(raw[page * page_bytes + half * sector_bytes :][:sector_bytes])
            existing[column : column + count] = payload[offset : offset + count]
            put_main(page, half, bytes(existing))
            cursor += count
            offset += count

    header = struct.pack(
        "<IIHHHHHHBB",
        0x53544E56,
        0,
        minimum,
        maximum,
        sector_count,
        sector_bytes,
        record_count,
        index_bytes,
        1,
        1,
    )
    put_logical(0, header)
    index = bytearray(index_sectors * sector_bytes)
    cursor = data_start
    for entry_index, identifier in enumerate(range(minimum, maximum + 1)):
        payload = records.get(identifier)
        if payload is None:
            continue
        cursor = (cursor + 3) & ~3
        body = struct.pack("<HHI", identifier, len(payload), 1)
        record = (
            struct.pack("<HH", nv_checksum(body), nv_checksum(payload))
            + body
            + payload
        )
        put_logical(cursor, record)
        entry = bytearray(struct.pack("<HHIII", 0, len(payload), cursor, 0, 0))
        struct.pack_into("<H", entry, 0, nv_checksum(entry[2:]))
        index[entry_index * index_bytes : (entry_index + 1) * index_bytes] = entry
        cursor += len(record)
    put_logical(primary * sector_bytes, bytes(index))
    put_logical(backup * sector_bytes, bytes(index))
    return bytes(raw)


def empty_remapping_blocks(*, blocks: int = 4, page_bytes: int = 2112) -> bytes:
    """Append marked tail blocks holding agreeing empty remapping records."""
    main = bytearray(b"\xff" * (blocks * 131072))
    struct.pack_into("<4sIHH", main, 0, b"_MAP", 0x102, 0, 0)
    struct.pack_into("<4sIHH", main, 131072, b"_MAP", 0x102, 0, 0)
    raw = bytearray()
    for offset in range(0, len(main), 2048):
        raw.extend(main[offset : offset + 2048])
        raw.extend(b"\xff" * (page_bytes - 2048))
    return bytes(raw)
