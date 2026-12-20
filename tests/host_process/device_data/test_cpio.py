# SPDX-License-Identifier: GPL-2.0-only
"""Check supplemental initramfs artifacts with GNU cpio and unsquashfs as readers."""

from __future__ import annotations

import hashlib
import os
import shutil
import subprocess
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.device_data.cpio import create_device_data_initramfs
from fplinux_cli.device_data.inputs import FirmwareInput

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture
def cpio() -> str:
    """Locate the external archive reader used by these artifact checks."""
    executable = shutil.which("cpio")
    if executable is None:
        pytest.skip("GNU cpio is required for archive extraction")
    return executable


@pytest.fixture
def unsquashfs() -> str:
    """Locate the independent squashfs reader used by these artifact checks."""
    executable = shutil.which("unsquashfs")
    if executable is None:
        pytest.skip("unsquashfs is required for firmware image checks")
    return executable


def _firmware(destination: str, contents: bytes) -> FirmwareInput:
    return FirmwareInput(
        source=destination.rsplit("/", 1)[-1],
        destination=destination,
        contents=contents,
        sha256=hashlib.sha256(contents).hexdigest(),
    )


def _extract(archive: bytes, directory: Path, cpio: str) -> None:
    extracted = subprocess.run(
        [
            cpio,
            "--extract",
            "--make-directories",
            "--no-absolute-filenames",
            "--no-preserve-owner",
            "--preserve-modification-time",
        ],
        input=archive,
        cwd=directory,
        capture_output=True,
        check=False,
        timeout=10,
    )
    assert extracted.returncode == 0, extracted.stderr.decode()


def _unsquash(image: Path, directory: Path, unsquashfs: str) -> Path:
    root = directory / "firmware"
    started = subprocess.run(
        [unsquashfs, "-no-progress", "-d", str(root), str(image)],
        capture_output=True,
        check=False,
        timeout=30,
    )
    assert started.returncode == 0, started.stderr.decode()
    return root


def _capsule_firmware(
    archive: bytes, directory: Path, cpio: str, unsquashfs: str
) -> tuple[dict[str, Path], Path]:
    directory.mkdir(parents=True, exist_ok=True)
    _extract(archive, directory, cpio)
    image = directory / "firmware.squashfs"
    assert image.is_file()
    root = _unsquash(image, directory, unsquashfs)
    files = {
        path.relative_to(root).as_posix(): path
        for path in root.rglob("*")
        if path.is_file()
    }
    return files, root


def test_firmware_archive_extracts_exact_private_data_and_ignores_board_maps(
    tmp_path: Path, cpio: str, unsquashfs: str
) -> None:
    bluetooth = b"controller\x00\x01"
    radio = b"radio\x02"
    profile = b"audio-profile\x00" * 1024
    calibration = b"LTEC\x01\x00\x00\x00\x00\x00\x00\x00"
    groups = {
        "bluetooth": (_firmware("chip/controller.bin", bluetooth),),
        "fm-radio": (_firmware("radio.bin", radio),),
        "audio-profile": (_firmware("fplinux/profile.bin", profile),),
        "lte-calibration": (_firmware("fplinux/lte.bin", calibration),),
        "board-maps": (_firmware("board.bin", b"board configuration"),),
    }

    archive = create_device_data_initramfs(groups)
    files, firmware_root = _capsule_firmware(archive, tmp_path, cpio, unsquashfs)
    root_files = {
        path.relative_to(tmp_path).as_posix()
        for path in tmp_path.iterdir()
        if path.is_file()
    }
    assert root_files == {"firmware.squashfs"}
    assert set(files) == {
        "chip/controller.bin",
        "radio.bin",
        "fplinux/profile.bin",
        "fplinux/lte.bin",
    }
    assert files["chip/controller.bin"].read_bytes() == bluetooth
    assert files["radio.bin"].read_bytes() == radio
    assert files["fplinux/profile.bin"].read_bytes() == profile
    assert files["fplinux/lte.bin"].read_bytes() == calibration
    assert firmware_root.stat().st_mode & 0o777 == 0o755
    for path in (firmware_root, *firmware_root.rglob("*")):
        assert path.stat().st_mode & 0o777 == (
            0o755 if path.is_dir() else 0o600
        )
        if path.is_file():
            assert path.stat().st_mtime == 0
    assert len(archive) % 512 == 0

    listed = subprocess.run(
        [cpio, "--list", "--verbose", "--numeric-uid-gid"],
        input=archive,
        env={**os.environ, "LC_ALL": "C", "TZ": "UTC"},
        capture_output=True,
        check=False,
        timeout=10,
    )
    assert listed.returncode == 0, listed.stderr.decode()
    assert listed.stdout
    for line in listed.stdout.decode().splitlines():
        assert line.split()[2:4] == ["0", "0"]
        assert line.split()[5:8] == ["Jan", "1", "1970"]


def test_equivalent_group_and_file_orders_produce_identical_archives() -> None:
    first = _firmware("z.bin", b"first")
    second = _firmware("a.bin", b"second")
    profile = _firmware("profile.bin", b"profile")

    forward = create_device_data_initramfs(
        {"bluetooth": (first, second), "audio-profile": (profile,)}
    )
    reverse = create_device_data_initramfs(
        {"audio-profile": (profile,), "bluetooth": (second, first)}
    )

    assert forward == reverse


def test_external_radio_data_reaches_the_capsule_and_calibration_changes_it(
    tmp_path: Path, cpio: str, unsquashfs: str
) -> None:
    image = bytes(range(256)) * 256
    calibration = b"fitted calibration\x00\r\n\x1a"
    mac = b"\x40\x45\xda\x6e\xc5\x0f"
    bluetooth = b"controller settings\x00"
    groups = {
        "wcn-firmware": (
            _firmware("radio/image.bin", image),
            _firmware("radio/calibration.bin", calibration),
            _firmware("radio/mac.bin", mac),
            _firmware("radio/bluetooth.bin", bluetooth),
        ),
    }
    archive = create_device_data_initramfs(groups)
    files, _root = _capsule_firmware(
        archive, tmp_path / "original", cpio, unsquashfs
    )

    assert files["radio/image.bin"].read_bytes() == image
    assert files["radio/calibration.bin"].read_bytes() == calibration
    assert files["radio/mac.bin"].read_bytes() == mac
    assert files["radio/bluetooth.bin"].read_bytes() == bluetooth
    assert all(path.stat().st_mode & 0o777 == 0o600 for path in files.values())

    groups["wcn-firmware"] = (
        groups["wcn-firmware"][0],
        _firmware("radio/calibration.bin", b"different fitted calibration"),
        *groups["wcn-firmware"][2:],
    )
    changed_archive = create_device_data_initramfs(groups)
    assert changed_archive != archive
    changed, _changed_root = _capsule_firmware(
        changed_archive, tmp_path / "changed", cpio, unsquashfs
    )
    assert changed["radio/calibration.bin"].read_bytes() == (
        b"different fitted calibration"
    )
    assert changed["radio/image.bin"].read_bytes() == image
    assert changed["radio/mac.bin"].read_bytes() == mac
    assert changed["radio/bluetooth.bin"].read_bytes() == bluetooth


def test_empty_firmware_archive_contains_no_configuration(tmp_path: Path, cpio: str) -> None:
    archive = create_device_data_initramfs({})
    _extract(archive, tmp_path, cpio)

    paths = {path.relative_to(tmp_path).as_posix() for path in tmp_path.rglob("*")}
    assert paths == set()
    assert len(archive) % 512 == 0


def test_duplicate_firmware_destinations_are_rejected() -> None:
    with pytest.raises(SystemExit, match="firmware destination already exists"):
        create_device_data_initramfs(
            {
                "bluetooth": (_firmware("shared.bin", b"controller"),),
                "fm-radio": (_firmware("shared.bin", b"radio"),),
            }
        )


def test_unsupported_usb_transport_is_rejected() -> None:
    with pytest.raises(SystemExit, match="unsupported USB transport"):
        create_device_data_initramfs({}, usb_transport="unknown")


@pytest.mark.parametrize(
    "destination",
    [
        "ums9117/gsm_dsp.bin",
        "ums9117/lte_dsp.bin",
        "fplinux/inoi244-lte-calibration-downloaded.bin",
        "fplinux/inoi244-lte-calibration-protect.bin",
    ],
)
def test_request_firmware_direct_destinations_stay_uncompressed_in_capsule(
    tmp_path: Path, cpio: str, unsquashfs: str, destination: str
) -> None:
    """The runtime image keeps request_firmware_direct() names and exact bytes."""
    contents = bytes(range(256)) * 32
    groups = {"lte-calibration": (_firmware(destination, contents),)}

    archive = create_device_data_initramfs(groups)
    files, _root = _capsule_firmware(
        archive, tmp_path, cpio, unsquashfs
    )

    assert set(files) == {destination}
    assert files[destination].read_bytes() == contents
    assert not files[destination].with_name(files[destination].name + ".xz").exists()
