# SPDX-License-Identifier: GPL-2.0-only
"""Test peer for the private audiod packet layouts."""

from __future__ import annotations

from io import BytesIO
from typing import TYPE_CHECKING

import cbor2

if TYPE_CHECKING:
    from socket import socket

SYNC = cbor2.dumps([7])
BLUETOOTH_LOST = cbor2.dumps([13])
RADIO_READY = b"\x81\x03"
_CLASSES = {"MEDIA": 1, "ALARM": 2}
_ACTIVITY_STATES = ("none", "paused", "held", "unavailable", "playing")
_STATUS_FIELDS = (
    "media",
    "alarm",
    "rate",
    "output",
    "applied",
    "speaker",
    "headphones",
    "jack",
    "plugged",
    "fm",
    "fm_active",
    "clock",
    "foreground",
    "pcm",
    "clipped",
    "error",
)


def set_volume(kind: str, level: int) -> bytes:
    return cbor2.dumps([1, _CLASSES[kind], level])


def volume_applied(kind: str, level: int) -> bytes:
    return cbor2.dumps([8, _CLASSES[kind], level])


def set_output(route: int) -> bytes:
    return cbor2.dumps([2, route])


def output_applied(route: int) -> bytes:
    return cbor2.dumps([9, route])


def set_bluetooth(address: str) -> bytes:
    return cbor2.dumps([12, address])


def output_error(error: int) -> bytes:
    return cbor2.dumps([10, error])


def app(pid: int, uid: int, *, background: bool = False) -> bytes:
    return cbor2.dumps([3, pid, uid, background])


def clock(pid: int, uid: int) -> bytes:
    return cbor2.dumps([4, pid, uid])


def gone(pid: int) -> bytes:
    return cbor2.dumps([5, pid])


def eligible(pid: int, *, enabled: bool) -> bytes:
    return cbor2.dumps([6, pid, enabled])


def _read_record(packet: bytes) -> list[int | bool]:
    stream = BytesIO(packet)
    record = cbor2.load(stream)
    assert isinstance(record, list)
    assert not stream.read(1)
    return record


def is_activity(packet: bytes) -> bool:
    return bool(packet) and _read_record(packet)[0] == 11


def activity(packet: bytes) -> tuple[int, int, str]:
    kind, pid, uid, state = _read_record(packet)
    assert kind == 11
    assert type(pid) is int
    assert 1 <= pid <= 2**31 - 1
    assert type(uid) is int
    assert 0 <= uid <= 2**32 - 2
    assert type(state) is int
    assert 0 <= state < len(_ACTIVITY_STATES)
    return pid, uid, _ACTIVITY_STATES[state]


def is_headphone_jack(packet: bytes) -> bool:
    return bool(packet) and _read_record(packet)[0] == 14


def headphone_jack(packet: bytes) -> bool:
    kind, plugged = _read_record(packet)
    assert kind == 14
    assert type(plugged) is bool
    return plugged


def status(client: socket) -> dict[str, int]:
    kind, *fields = _read_record(client.recv(512))
    assert kind == 1
    assert all(type(value) is int for value in (*fields[:5], *fields[-2:]))
    assert all(type(value) is bool for value in fields[5:-2])
    assert client.recv(1) == b""
    return dict(zip(_STATUS_FIELDS, fields, strict=True))


def radio_play(frequency: int) -> bytes:
    return cbor2.dumps([2, frequency])
