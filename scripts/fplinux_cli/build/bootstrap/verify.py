# SPDX-License-Identifier: GPL-2.0-only
"""Validate the DT and wire contracts shared by the boot producers."""

from __future__ import annotations

from fplinux_cli.build.device_tree import DeviceTreeError, exact_path_properties
from fplinux_cli.common import fail

RAM_SESSION_BYTES = 512
RAM_SESSION_ALIGNMENT = 64

_RNG_SEED_MARKER = bytes([0xA1]) * 64
_DTB_MARKERS = {
    "fplinux,ssh-client-key": bytes([0xB2]) * 68,
    "fplinux,session-id": bytes([0xC3]) * 32,
    "fplinux,usb-session": bytes([0xD4]) * 256,
}


def verify_forbidden_dtb_markers(tree: bytes, forbidden_markers: list[str]) -> None:
    """Preserve the selected target's RAM-only storage exclusion policy."""
    lowered = tree.lower()
    for marker in forbidden_markers:
        if marker.lower().encode() in lowered:
            fail(f"target DTB contains forbidden storage marker {marker}")


def verify_session_dtb(tree: bytes) -> None:
    """Require one canonical marker for each RAM-session DT property."""
    try:
        properties = exact_path_properties(tree, ("/chosen", "/fplinux-session"))
    except DeviceTreeError as error:
        fail(str(error))
    chosen = properties["/chosen"]
    session = properties["/fplinux-session"]
    if chosen.get("rng-seed") != _RNG_SEED_MARKER:
        fail("target DTB /chosen rng-seed does not contain its canonical marker")
    if tree.count(_RNG_SEED_MARKER) != 1:
        fail("target DTB marker rng-seed must occur exactly once")
    if session.get("compatible") != b"fplinux,ram-session\0":
        fail("target DTB /fplinux-session has an invalid compatible")
    for name, marker in _DTB_MARKERS.items():
        if session.get(name) != marker:
            fail(f"target DTB /fplinux-session {name} does not contain its canonical marker")
        if tree.count(marker) != 1:
            fail(f"target DTB marker {name} must occur exactly once")
