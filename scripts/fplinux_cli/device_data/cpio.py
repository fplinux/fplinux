# SPDX-License-Identifier: GPL-2.0-only
"""Create deterministic supplemental initramfs archives from admitted device data."""

from __future__ import annotations

import os
import stat
import subprocess
import tempfile
from pathlib import Path, PurePosixPath
from typing import TYPE_CHECKING

from fplinux_cli.common import fail

if TYPE_CHECKING:
    from collections.abc import Mapping, Sequence

    from .inputs import FirmwareInput

FIRMWARE_IMAGE_NAME = "firmware.squashfs"
FIRMWARE_GROUPS = (
    "bluetooth",
    "fm-radio",
    "audio-profile",
    "lte-calibration",
    "wcn-firmware",
    "modem-dsp",
    "mocord",
)


def firmware_files(
    groups: Mapping[str, Sequence[FirmwareInput]],
) -> dict[str, bytes]:
    """Return each admitted firmware destination and its unmodified bytes."""
    files: dict[str, bytes] = {}
    for group in FIRMWARE_GROUPS:
        for firmware in groups.get(group, ()):
            path = firmware.destination
            if path in files:
                fail(f"firmware destination already exists: {path}")
            files[path] = firmware.contents
    return files


def build_device_data_squashfs(files: Mapping[str, bytes]) -> bytes:
    """Build one deterministic read-only image rooted at the firmware directory."""
    if not files:
        fail("firmware image requires at least one file")
    with tempfile.TemporaryDirectory(prefix="fplinux-firmware-") as temporary:
        root = Path(temporary)
        root.chmod(0o755)
        for path, contents in sorted(files.items()):
            relative = PurePosixPath(path)
            if relative.is_absolute() or ".." in relative.parts:
                fail(f"firmware destination is invalid: {path}")
            destination = root.joinpath(*relative.parts)
            try:
                destination.parent.mkdir(parents=True, mode=0o755, exist_ok=True)
                destination.write_bytes(contents)
                destination.chmod(0o600)
            except OSError as error:
                fail(f"firmware image cannot stage {path}: {error}")
        image = root / "firmware.squashfs"
        processed = str(min(8, os.cpu_count() or 1))
        command = [
            "mksquashfs",
            str(root),
            str(image),
            "-noappend",
            "-no-progress",
            "-exit-on-error",
            "-all-root",
            "-comp",
            "xz",
            # 1 MB blocks keep the packed capsule at ~14.18 MB. 256K blocks
            # (needed only for GFP_NOIO page-fault reads) grow it to 14.46 MB,
            # which no longer fits the ~30 MB boot RAM left for the roots
            # tmpfs after the initrd reservation on this 54 MB memory node.
            "-b",
            "1M",
            "-Xdict-size",
            "100%",
            "-repro-time",
            "0",
            "-no-xattrs",
            "-processors",
            processed,
        ]
        try:
            result = subprocess.run(
                command,
                capture_output=True,
                check=False,
                timeout=300,
            )
        except (OSError, subprocess.TimeoutExpired) as error:
            fail(f"firmware image build failed: {error}")
        if result.returncode != 0:
            fail(
                "firmware image build failed: "
                + result.stderr.decode("utf-8", "replace").strip()
            )
        try:
            return image.read_bytes()
        except OSError as error:
            fail(f"firmware image cannot be read: {error}")


def create_device_data_initramfs(
    groups: Mapping[str, Sequence[FirmwareInput]],
    *,
    usb_transport: str | None = None,
    preparation: bool = False,
) -> bytes:
    """Package runtime firmware, USB transport and an optional preparation marker as newc."""
    if usb_transport not in (None, "ncm", "rndis"):
        fail(f"unsupported USB transport: {usb_transport}")
    files: dict[str, bytes] = {}
    firmware = firmware_files(groups)
    if firmware:
        files[FIRMWARE_IMAGE_NAME] = build_device_data_squashfs(firmware)
    if usb_transport == "rndis":
        files["etc/fplinux/usb-transport"] = b"rndis\n"
    if preparation:
        files["etc/fplinux/preparation"] = b"1\n"

    directories: set[str] = set()
    for path in files:
        directories.update(
            parent.as_posix() for parent in PurePosixPath(path).parents if parent.parts
        )
    if directories.intersection(files):
        fail("firmware destination conflicts with a parent directory")

    archive = bytearray()
    for inode, path in enumerate(sorted(directories | files.keys()), start=1):
        if path in directories:
            mode = stat.S_IFDIR | 0o755
            contents = b""
        else:
            mode = stat.S_IFREG | 0o600
            contents = files[path]
        _append_entry(archive, path, contents, inode=inode, mode=mode)
    _append_entry(archive, "TRAILER!!!", b"", inode=0, mode=0)
    archive.extend(b"\0" * (-len(archive) % 512))
    return bytes(archive)


def _append_entry(
    archive: bytearray,
    path: str,
    contents: bytes,
    *,
    inode: int,
    mode: int,
) -> None:
    """Append a newc entry with zero ownership and time and four-byte alignment."""
    name = path.encode("utf-8") + b"\0"
    fields = (
        inode,
        mode,
        0,  # uid
        0,  # gid
        2 if stat.S_ISDIR(mode) else 1,
        0,  # mtime
        len(contents),
        0,  # device major
        0,  # device minor
        0,  # special device major
        0,  # special device minor
        len(name),
        0,  # checksum for the newc format
    )
    archive.extend(("070701" + "".join(f"{value:08x}" for value in fields)).encode("ascii"))
    archive.extend(name)
    archive.extend(b"\0" * (-len(archive) % 4))
    archive.extend(contents)
    archive.extend(b"\0" * (-len(contents) % 4))
