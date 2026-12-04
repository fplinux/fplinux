# SPDX-License-Identifier: GPL-2.0-only
"""Bundled RAM stages and bounded per-session FDT upload preparation."""

from __future__ import annotations

import os
import shutil
import struct
import zlib
from pathlib import Path
from unittest import mock

import pytest
from fplinux_cli.build.device_tree import DeviceTreeError, all_path_properties
from fplinux_cli.device_data.cpio import create_device_data_initramfs
from fplinux_cli.runtime.connection import SessionResumedError

from tests import ROOT
from tests.host_process.runtime.sc9820e.fixtures import (
    load_program,
    loader_images,
    prepare_runtime,
    session_record,
    session_tree,
)
from tests.small.runtime.adapter_fixtures import FakeClock

ADAPTER = load_program("sc9820e_host_adapter", ROOT / "platforms/sc9820e/host/adapter.py")


@pytest.fixture
def bootrom_device(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    """Provide real sysfs-shaped identity files and a harmless character device."""
    selected = tmp_path / "sysfs/3-2.6"
    selected.mkdir(parents=True)
    for filename, value in {
        "idVendor": "1782",
        "idProduct": "4d00",
        "busnum": "3",
        "devnum": "41",
    }.items():
        (selected / filename).write_text(value + "\n", encoding="ascii")
    node = tmp_path / "nodes/003/041"
    node.parent.mkdir(parents=True)
    node.symlink_to("/dev/null")
    monkeypatch.setattr(ADAPTER, "USB_DEVICES", tmp_path / "sysfs")
    monkeypatch.setattr(ADAPTER, "USB_NODES", tmp_path / "nodes")
    return selected


def test_bootrom_selection_waits_for_node_access_after_enumeration(
    bootrom_device: Path,
) -> None:
    clock = FakeClock()
    open_node = os.open

    def access_after_udev(path: Path, flags: int) -> int:
        if clock.now < 0.15:
            raise PermissionError
        return open_node(path, flags)

    with (
        mock.patch.object(ADAPTER.os, "open", side_effect=access_after_udev),
        mock.patch.object(ADAPTER.time, "monotonic", clock.monotonic),
        mock.patch.object(ADAPTER.time, "sleep", clock.sleep),
    ):
        result = ADAPTER._select_bootrom(  # noqa: SLF001 -- exercise USB selection before upload.
            {"vendor_id": 0x1782, "product_id": 0x4D00},
            deadline=300,
            on_wait=lambda: pytest.fail("an enumerated BootROM must be selected first"),
        )

    assert result == (bootrom_device, 3, 41)
    assert clock.now == pytest.approx(0.15)


def test_bootrom_wait_can_resume_a_saved_session_without_opening_usb(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """The old Linux device may cancel the candidate before the first BootROM open."""
    usb = tmp_path / "usb"
    usb.mkdir()
    monkeypatch.setattr(ADAPTER, "USB_DEVICES", usb)
    previous = {"session_id": "previous"}

    def resume_previous() -> None:
        raise SessionResumedError(previous)

    with (
        mock.patch.object(ADAPTER.os, "open") as open_bootrom,
        pytest.raises(SessionResumedError) as resumed,
    ):
        ADAPTER._select_bootrom(  # noqa: SLF001 -- exercise selection before the first USB open.
            {"vendor_id": 0x1782, "product_id": 0x4D00},
            deadline=float("inf"),
            on_wait=resume_previous,
        )

    assert resumed.value.session == previous
    open_bootrom.assert_not_called()


@pytest.mark.parametrize(("deadline", "elapsed"), [(300.0, 1.0), (0.12, 0.12)])
@pytest.mark.usefixtures("bootrom_device")
def test_bootrom_selection_bounds_persistent_access_denial(
    deadline: float, elapsed: float
) -> None:
    clock = FakeClock()
    with (
        mock.patch.object(ADAPTER.os, "open", side_effect=PermissionError),
        mock.patch.object(ADAPTER.time, "monotonic", clock.monotonic),
        mock.patch.object(ADAPTER.time, "sleep", clock.sleep),
        pytest.raises(SystemExit, match="not readable and writable; install the documented udev"),
    ):
        ADAPTER._select_bootrom(  # noqa: SLF001 -- exercise USB selection before upload.
            {"vendor_id": 0x1782, "product_id": 0x4D00}, deadline=deadline
        )

    assert clock.now == pytest.approx(elapsed)


def test_bootrom_selection_rejects_ambiguity_while_waiting_for_node_access(
    bootrom_device: Path,
) -> None:
    clock = FakeClock()

    def second_phone_appears(seconds: float) -> None:
        clock.sleep(seconds)
        shutil.copytree(bootrom_device, bootrom_device.with_name("3-2.7"))

    with (
        mock.patch.object(ADAPTER.os, "open", side_effect=PermissionError),
        mock.patch.object(ADAPTER.time, "monotonic", clock.monotonic),
        mock.patch.object(ADAPTER.time, "sleep", second_phone_appears),
        pytest.raises(SystemExit, match="more than one BootROM USB device"),
    ):
        ADAPTER._select_bootrom(  # noqa: SLF001 -- exercise USB selection before upload.
            {"vendor_id": 0x1782, "product_id": 0x4D00}, deadline=300
        )


@pytest.mark.parametrize("initramfs_bytes", [None, 0x1C], ids=["canonical", "supplemental"])
def test_dtb_personalization_changes_only_exact_properties_and_preserves_decoys(
    initramfs_bytes: int | None,
) -> None:
    tree, record = session_tree(), session_record()
    expected = bytearray(tree)
    for marker, value in (
        (b"\xa1" * 64, bytes(range(64))),
        (b"\xc3" * 32, bytes(range(1, 33))),
        (b"\xb2" * 68, record[112:180]),
        (b"\xd4" * 256, record[180:436]),
    ):
        # The fixture puts a decoy before each real property, in the root node.
        assert tree.count(marker) == 2
        offset = tree.rindex(marker)
        expected[offset : offset + len(marker)] = value
    if initramfs_bytes is not None:
        offset = tree.index(bytes.fromhex("85500007"))
        expected[offset : offset + 4] = bytes.fromhex("8550001c")
    result = ADAPTER.personalize_dtb(
        tree, record, {"load_address": 0x85500000, "size": 7}, initramfs_bytes=initramfs_bytes
    )
    assert result == bytes(expected)


def test_build_accepts_zero_structure_padding_but_loader_requires_an_exact_end() -> None:
    original = session_tree()
    strings = struct.unpack_from(">I", original, 12)[0]
    size = struct.unpack_from(">I", original, 36)[0]
    extended = bytearray(original[:strings] + bytes(4) + original[strings:])
    struct.pack_into(">I", extended, 4, len(extended))
    struct.pack_into(">I", extended, 12, strings + 4)
    struct.pack_into(">I", extended, 36, size + 4)
    tree = bytes(extended)

    assert all_path_properties(tree)["/chosen"]["rng-seed"] == b"\xa1" * 64
    with pytest.raises(SystemExit, match=r"structure (termination|token)"):
        ADAPTER.personalize_dtb(tree, session_record(), {"load_address": 0x85500000, "size": 7})


def test_dtb_personalization_rejects_session_marker_on_the_wrong_node() -> None:
    tree = session_tree(seed_path="wrong-chosen")
    with pytest.raises(SystemExit, match="canonical session marker"):
        ADAPTER.personalize_dtb(tree, session_record(), {"load_address": 0x85500000, "size": 7})


def test_build_and_loader_reject_duplicate_properties_on_an_exact_path() -> None:
    tree = session_tree(duplicate=True)

    with pytest.raises(DeviceTreeError, match="repeats property rng-seed"):
        all_path_properties(tree)
    with pytest.raises(SystemExit, match=r"repeats.*property"):
        ADAPTER.personalize_dtb(tree, session_record(), {"load_address": 0x85500000, "size": 7})


def test_dtb_personalization_rejects_a_property_escaping_the_structure_block() -> None:
    tree = bytearray(session_tree())
    # The first property header follows the root begin token and padded empty name.
    structure = struct.unpack_from(">I", tree, 8)[0]
    struct.pack_into(">I", tree, structure + 12, 0xFFFFFFFF)
    with pytest.raises(SystemExit, match="property is outside"):
        ADAPTER.personalize_dtb(
            bytes(tree), session_record(), {"load_address": 0x85500000, "size": 7}
        )


def test_prepare_uploads_extracts_private_regions_without_changing_the_session_image(
    tmp_path: Path,
) -> None:
    runtime, session, assets = prepare_runtime(tmp_path)
    before = Path(session["image"]).read_bytes()
    uploads_directory = tmp_path / "uploads"
    uploads_directory.mkdir()
    ADAPTER.adapter_config(runtime["adapter"])
    uploads = ADAPTER.prepare_uploads(tmp_path, runtime, session, uploads_directory)
    assert uploads["entry"].read_bytes() == b"entry123"
    assert uploads["kernel"].read_bytes() == b"kernel123"
    assert uploads["initramfs"].read_bytes() == b"root123"
    assert all_path_properties(uploads["dtb"].read_bytes())["/chosen"]["rng-seed"] == bytes(
        range(64)
    )
    assert all(path.stat().st_mode & 0o777 == 0o600 for path in uploads.values())
    assert Path(session["image"]).read_bytes() == before
    assert {path.name: path.read_bytes() for path in assets.iterdir()} == {
        f"{role}.bin": data for role, data in loader_images().items()
    }
    assert uploads["fdl1"].read_bytes() == b"DHTBfirst-stage"
    assert uploads["fdl2"].read_bytes() == b"DHTBboard-initializer"
    assert uploads["sml"].read_bytes() == b"secure-monitor"


def test_supplemental_initramfs_updates_uploaded_extent_and_dtb(tmp_path: Path) -> None:
    """Host transport configuration extends the private upload, not the canonical image."""
    runtime, session, _assets = prepare_runtime(tmp_path)
    original = Path(session["image"]).read_bytes()
    capsule = tmp_path / "configuration.cpio"
    capsule.write_bytes(b"supplemental archive")
    output = tmp_path / "uploads"
    output.mkdir()
    uploads = ADAPTER.prepare_uploads(
        tmp_path, runtime, session, output, device_data=capsule, expected_flags=0
    )
    assert uploads["initramfs"].read_bytes() == b"root123\0supplemental archive"
    chosen = all_path_properties(uploads["dtb"].read_bytes())["/chosen"]
    assert chosen["linux,initrd-start"] == bytes.fromhex("85500000")
    assert chosen["linux,initrd-end"] == bytes.fromhex("8550001c")
    assert Path(session["image"]).read_bytes() == original


def test_supplemental_initramfs_cannot_overlap_another_upload(tmp_path: Path) -> None:
    runtime, session, _assets = prepare_runtime(tmp_path)
    runtime["adapter"]["loader"]["sml_load"] = 0x85500010
    capsule = tmp_path / "configuration.cpio"
    capsule.write_bytes(b"supplemental archive")
    output = tmp_path / "uploads"
    output.mkdir()
    with pytest.raises(SystemExit, match="overlaps"):
        ADAPTER.prepare_uploads(tmp_path, runtime, session, output, device_data=capsule)
    assert not list(output.iterdir())


def test_supplement_does_not_hide_an_incorrect_canonical_dtb_extent(tmp_path: Path) -> None:
    runtime, session, _assets = prepare_runtime(tmp_path)
    runtime["adapter"]["regions"]["initramfs"]["size"] = 8
    capsule = tmp_path / "configuration.cpio"
    capsule.write_bytes(b"supplemental archive")
    output = tmp_path / "uploads"
    output.mkdir()
    with pytest.raises(SystemExit, match="DTB linux,initrd-end"):
        ADAPTER.prepare_uploads(tmp_path, runtime, session, output, device_data=capsule)


def test_card_boot_uploads_only_the_entry_and_bound_session_record(
    tmp_path: Path,
) -> None:
    """The validated session travels over USB, but kernel, DTB and initramfs stay on the card."""
    runtime, session, _assets = prepare_runtime(tmp_path, card_boot=True)
    before = Path(session["image"]).read_bytes()
    output = tmp_path / "uploads"
    output.mkdir()
    ADAPTER.adapter_config(runtime["adapter"])
    uploads = ADAPTER.prepare_uploads(tmp_path, runtime, session, output)
    assert uploads["entry"].read_bytes() == b"entry123"
    assert uploads["session"].read_bytes() == session_record()
    assert set(uploads) == {"fdl1", "fdl2", "sml", "entry", "session"}
    assert all(path.stat().st_mode & 0o777 == 0o600 for path in uploads.values())
    assert Path(session["image"]).read_bytes() == before
    arguments = ADAPTER.loader_arguments(
        tmp_path / "loader", uploads, runtime["adapter"], bus=3, device=41
    )
    writes = [
        arguments[index + 4] for index, value in enumerate(arguments) if value == "write_data"
    ]
    assert writes == [str(uploads[role]) for role in ("sml", "session", "entry")]


def test_ram_dtb_must_describe_the_uploaded_initramfs() -> None:
    tree = session_tree(with_initrd=False)
    with pytest.raises(SystemExit, match="initramfs"):
        ADAPTER.personalize_dtb(tree, session_record(), {"load_address": 0x85500000, "size": 7})


@pytest.mark.parametrize(("flags", "features", "purpose"), [(0, 0, 0), (5, 5, 0), (16, 0, 1)])
def test_session_sets_features_and_purpose(flags: int, features: int, purpose: int) -> None:
    record = bytearray(session_record())
    record[8:12] = flags.to_bytes(4, "little")
    tree = session_tree()
    result = ADAPTER.personalize_dtb(tree, bytes(record), {"load_address": 0x85500000, "size": 7})
    session = all_path_properties(result)["/fplinux-session"]
    assert session["fplinux,features"] == features.to_bytes(4, "big")
    assert session["fplinux,boot-purpose"] == purpose.to_bytes(4, "big")


def test_partial_features_upload_personalizes_dtb_and_appends_capsule(tmp_path: Path) -> None:
    runtime, session, _assets = prepare_runtime(tmp_path)
    image_path = Path(session["image"])
    image = bytearray(image_path.read_bytes())
    offset = runtime["personalization"]["offset"]
    record = bytearray(image[offset : offset + 512])
    record[8:12] = b"\5\0\0\0"
    struct.pack_into("<I", record, 508, zlib.crc32(record[:508]))
    image[offset : offset + 512] = record
    image_path.write_bytes(image)
    capsule = tmp_path / "device-data.cpio"
    capsule.write_bytes(create_device_data_initramfs({}))
    output = tmp_path / "uploads"
    output.mkdir()
    uploads = ADAPTER.prepare_uploads(
        tmp_path, runtime, session, output, device_data=capsule, expected_flags=5
    )
    assert (
        all_path_properties(uploads["dtb"].read_bytes())["/fplinux-session"]["fplinux,features"]
        == b"\0\0\0\5"
    )
    assert uploads["initramfs"].read_bytes() == b"root123\0" + capsule.read_bytes()


def test_card_boot_rejects_non_neutral_session_flags(tmp_path: Path) -> None:
    runtime, session, _assets = prepare_runtime(tmp_path, card_boot=True)
    image_path = Path(session["image"])
    image = bytearray(image_path.read_bytes())
    offset = runtime["personalization"]["offset"]
    record = bytearray(image[offset : offset + 512])
    record[8:12] = b"\1\0\0\0"
    struct.pack_into("<I", record, 508, zlib.crc32(record[:508]))
    image[offset : offset + 512] = record
    image_path.write_bytes(image)
    output = tmp_path / "uploads"
    output.mkdir()
    with pytest.raises(SystemExit, match="microSD boot requires a neutral session record"):
        ADAPTER.prepare_uploads(tmp_path, runtime, session, output)
    assert not list(output.iterdir())


def test_reader_upload_sets_purpose_without_features_or_capsule(tmp_path: Path) -> None:
    runtime, session, _assets = prepare_runtime(tmp_path)
    image_path = Path(session["image"])
    image = bytearray(image_path.read_bytes())
    offset = runtime["personalization"]["offset"]
    record = bytearray(image[offset : offset + 512])
    record[8:12] = b"\x10\0\0\0"
    struct.pack_into("<I", record, 508, zlib.crc32(record[:508]))
    image[offset : offset + 512] = record
    image_path.write_bytes(image)
    output = tmp_path / "uploads"
    output.mkdir()

    uploads = ADAPTER.prepare_uploads(tmp_path, runtime, session, output, expected_flags=16)
    properties = all_path_properties(uploads["dtb"].read_bytes())["/fplinux-session"]
    assert properties["fplinux,features"] == b"\0" * 4
    assert properties["fplinux,boot-purpose"] == b"\0\0\0\1"
    assert uploads["initramfs"].read_bytes() == b"root123"


@pytest.mark.parametrize(("flags", "expected_flags"), [(0, 16), (16, 0), (3, 5)])
def test_upload_rejects_session_record_with_unexpected_features_or_purpose(
    tmp_path: Path, flags: int, expected_flags: int
) -> None:
    runtime, session, _assets = prepare_runtime(tmp_path)
    image_path = Path(session["image"])
    image = bytearray(image_path.read_bytes())
    offset = runtime["personalization"]["offset"]
    record = bytearray(image[offset : offset + 512])
    struct.pack_into("<I", record, 8, flags)
    struct.pack_into("<I", record, 508, zlib.crc32(record[:508]))
    image[offset : offset + 512] = record
    image_path.write_bytes(image)
    output = tmp_path / "uploads"
    output.mkdir()

    with pytest.raises(SystemExit, match="session features differ"):
        ADAPTER.prepare_uploads(tmp_path, runtime, session, output, expected_flags=expected_flags)
    assert not list(output.iterdir())


@pytest.mark.parametrize(
    "damage", ["overlap", "outside", "session-crc", "wrong-session", "initrd-bound"]
)
def test_prepare_uploads_rejects_inconsistent_images_before_an_upload(
    tmp_path: Path, damage: str
) -> None:
    runtime, session, _assets = prepare_runtime(tmp_path)
    regions = runtime["adapter"]["regions"]
    if damage == "overlap":
        regions["kernel"]["offset"] = 0
    elif damage == "outside":
        regions["initramfs"]["size"] = 0xFFFF
    elif damage == "wrong-session":
        session["session_id"] = "0" * 64
    elif damage == "initrd-bound":
        regions["initramfs"]["size"] = 8
    else:
        image = bytearray(Path(session["image"]).read_bytes())
        image[runtime["personalization"]["offset"] + 48] ^= 1
        Path(session["image"]).write_bytes(image)
    output = tmp_path / "uploads"
    output.mkdir()
    with pytest.raises(SystemExit, match="SC9820E"):
        ADAPTER.prepare_uploads(tmp_path, runtime, session, output)


def test_prepare_uploads_rejects_a_missing_bundled_loader(tmp_path: Path) -> None:
    runtime, session, assets = prepare_runtime(tmp_path)
    (assets / "fdl1.bin").unlink()
    output = tmp_path / "uploads"
    output.mkdir()
    with pytest.raises(SystemExit, match="bundled fdl1 loader is missing"):
        ADAPTER.prepare_uploads(tmp_path, runtime, session, output)
    assert list(output.iterdir()) == []


@pytest.mark.parametrize("role", ["kernel", "sml", "fdl2"])
def test_uploads_cannot_overwrite_the_live_loader_stack(tmp_path: Path, role: str) -> None:
    """Reject RAM writes that reach the live stack before starting a USB transfer."""
    runtime, session, _assets = prepare_runtime(tmp_path)
    if role == "kernel":
        runtime["adapter"]["regions"][role]["load_address"] = 0x808DFFFC
    else:
        runtime["adapter"]["loader"][f"{role}_load"] = 0x808E0000
    output = tmp_path / "uploads"
    output.mkdir()
    with pytest.raises(SystemExit, match=f"{role} overlaps loader stack guard"):
        ADAPTER.prepare_uploads(tmp_path, runtime, session, output)
    assert list(output.iterdir()) == []
