# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic INOI 244 CP/AP partition payloads for device-data preparation tests."""

from __future__ import annotations

import struct

from fplinux_cli.device_data import mocord as mocord_data


def _dhtb_image(payload: bytes) -> bytes:
    """Wrap one payload in the minimal DHTB header read by prepare_mocord()."""
    header = bytearray(0x200)
    header[:4] = b"DHTB"
    struct.pack_into("<I", header, 0x30, len(payload))
    return bytes(header) + payload


def _compressed_rw_stream() -> tuple[int, bytes]:
    """Build a valid record-0 LZ stream ending at the verified CP stream end."""
    size = mocord_data.EXPECTED_RECORDS[0][2]
    end = 0x8158C875 - mocord_data.CP_BASE
    # Each match chunk costs three bytes and emits match+2 bytes.  Pick the
    # smallest chunk count that reaches the exact output size, keeping the
    # stream after the descriptor table so it cannot overwrite it.
    chunks = (size - 1 + 256) // 257
    remaining = size - 1 - 2 * chunks
    stream = bytearray((0x00, 2, 0, 0x41))
    for index in range(chunks):
        match = min(255, remaining - (chunks - 1 - index))
        stream.extend((0x01, match, 1))
        remaining -= match
    assert remaining == 0
    source = end - len(stream)
    assert source > mocord_data.DESC_END - mocord_data.CP_BASE
    return source, bytes(stream)


def mocord_cp_partition() -> bytes:
    """Return one synthetic CP partition whose DHTB payload passes validation."""
    payload = bytearray(mocord_data.CP_SIZE)
    source, stream = _compressed_rw_stream()
    payload[source : source + len(stream)] = stream

    descriptor = mocord_data.DESC_BASE - mocord_data.CP_BASE
    records = (
        (
            mocord_data.CP_BASE + source,
            mocord_data.RW_BASE,
            mocord_data.EXPECTED_RECORDS[0][2],
            mocord_data.HANDLER_DECOMPRESS,
        ),
        (
            mocord_data.CP_BASE + 0x100,
            0x0,
            0x1744,
            mocord_data.HANDLER_MEMCPY,
        ),
        (
            mocord_data.CP_BASE + 0x2000,
            0x1744,
            0xCC,
            mocord_data.HANDLER_MEMCPY,
        ),
        *(
            (mocord_data.CP_BASE + 0x100, destination, size, handler)
            for handler, destination, size in mocord_data.EXPECTED_RECORDS[3:]
        ),
    )
    for index, record in enumerate(records):
        struct.pack_into("<4I", payload, descriptor + index * 16, *record)
    struct.pack_into(
        "<I", payload, mocord_data.DESC_END - mocord_data.CP_BASE, 0x45
    )
    return _dhtb_image(bytes(payload))


def mocord_ap_partition() -> bytes:
    """Return one synthetic AP partition whose DHTB payload passes validation."""
    return _dhtb_image(bytes(mocord_data.AP_SIZE))
