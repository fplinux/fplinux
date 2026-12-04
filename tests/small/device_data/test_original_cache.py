# SPDX-License-Identifier: GPL-2.0-only
"""Shared original-file reuse preserves independent groups and tracks actual producers."""

from __future__ import annotations

import json
from dataclasses import replace
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.device_data.cache import current_original_files, prepared_originals_current
from fplinux_cli.device_data.formats import AudioProfileContext
from fplinux_cli.device_data.original_files import save_original_files
from fplinux_cli.device_data.prepare import DeviceDataSpec, DeviceDataTools, prepare_from_originals

from tests import ROOT

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture
def original_spec() -> DeviceDataSpec:
    """Use a target transform double while exercising real admission and atomic publication."""
    return DeviceDataSpec(
        target="example",
        parser=None,
        originals_parser=ROOT / "tests/fixtures/original-files/audio_parser.py",
        preparation_recipe="b" * 64,
        audio=AudioProfileContext(
            machine_compatible=b"test,phone",
            speaker_vibration=False,
            speaker_from_headphones=False,
            headfree_headphones_only=False,
        ),
        groups={
            "audio-profile": [{"source": "audio.bin", "destination": "audio.bin"}],
            "wcn-firmware": [{"source": "radio.bin", "destination": "radio.bin", "size": 5}],
        },
        required_groups=("audio-profile",),
        emmc={
            "raw_device": "/dev/mmcblk1",
            "acquisition_recipe": "a" * 64,
            "files": [
                {
                    "name": "audio.conf",
                    "locations": [["system", "/etc/audio.conf"]],
                    "max_bytes": 64,
                }
            ],
        },
    )


def test_explicit_originals_without_an_acquisition_recipe_are_reusable_and_digest_checked(
    tmp_path: Path, original_spec: DeviceDataSpec
) -> None:
    """A manually retained source has no physical-reader contract but still admits exact bytes."""
    spec = replace(original_spec, emmc=None)
    manifest = save_original_files(
        "example",
        {"audio.conf": b"source settings"},
        tmp_path / "originals",
        acquisition_recipe=None,
    )

    source = current_original_files(spec, manifest.parent)
    assert source is not None
    assert source.files == {"audio.conf": b"source settings"}
    assert source.acquisition_recipe is None
    assert "acquisition_recipe" not in json.loads(manifest.read_bytes())
    assert current_original_files(replace(spec, preparation_recipe="c" * 64), manifest.parent) == (
        source
    )

    (manifest.parent / "audio.conf").write_bytes(b"source settingS")
    assert current_original_files(spec, manifest.parent) is None


def test_audio_refresh_does_not_preserve_unreceipted_optional_radio(
    tmp_path: Path, original_spec: DeviceDataSpec
) -> None:
    phone = tmp_path / "phone"
    radio = phone / "groups/wcn-firmware"
    radio.mkdir(parents=True)
    (radio / "radio.bin").write_bytes(b"radio")
    manifest = save_original_files(
        "example",
        {"audio.conf": b"source settings"},
        tmp_path / "originals",
        acquisition_recipe="a" * 64,
    )
    source = current_original_files(original_spec, manifest.parent)
    assert source is not None

    prepare_from_originals(original_spec, manifest, phone, DeviceDataTools(), replace=True)

    assert not radio.exists()
    assert (phone / "groups/audio-profile/audio.bin").read_bytes() == b"encoded:source settings"
    receipt = json.loads((phone / "receipt.json").read_bytes())
    assert [group["name"] for group in receipt["groups"]] == ["audio-profile"]
    assert prepared_originals_current(original_spec, DeviceDataTools(), phone, source)

    changed = replace(original_spec, preparation_recipe="c" * 64)
    assert current_original_files(changed, manifest.parent) == source
    assert not prepared_originals_current(changed, DeviceDataTools(), phone, source)
    prepare_from_originals(changed, manifest, phone, DeviceDataTools(), replace=True)
    assert prepared_originals_current(changed, DeviceDataTools(), phone, source)
    assert not radio.exists()


def test_original_groups_keep_separate_source_receipts_across_refreshes(
    tmp_path: Path, original_spec: DeviceDataSpec
) -> None:
    spec = replace(
        original_spec,
        originals_parser=ROOT / "tests/fixtures/original-files/independent_parser.py",
        emmc=None,
    )
    phone = tmp_path / "phone"
    radio = save_original_files(
        "example", {"radio.conf": b"radio"}, tmp_path / "radio-source", acquisition_recipe=None
    )
    audio = save_original_files(
        "example",
        {"audio.conf": b"source settings"},
        tmp_path / "audio-source",
        acquisition_recipe=None,
    )
    prepare_from_originals(spec, radio, phone, DeviceDataTools())
    prepare_from_originals(spec, audio, phone, DeviceDataTools(), replace=True)

    assert (phone / "groups/wcn-firmware/radio.bin").read_bytes() == b"radio"
    assert (phone / "groups/audio-profile/audio.bin").read_bytes() == b"encoded:source settings"
    receipt = json.loads((phone / "receipt.json").read_bytes())
    assert receipt["source"]["sha256"] != receipt["other_sources"][0]["source"]["sha256"]
    assert receipt["other_sources"][0]["groups"][0]["name"] == "wcn-firmware"
    source = current_original_files(spec, audio.parent)
    assert source is not None
    assert prepared_originals_current(spec, DeviceDataTools(), phone, source)


def test_new_acquisition_does_not_reuse_files_from_another_reader(
    tmp_path: Path, original_spec: DeviceDataSpec
) -> None:
    manifest = save_original_files(
        "example",
        {"audio.conf": b"source settings"},
        tmp_path / "originals",
        acquisition_recipe="a" * 64,
    )
    assert current_original_files(original_spec, manifest.parent) is not None
    assert original_spec.emmc is not None
    changed = replace(original_spec, emmc={**original_spec.emmc, "acquisition_recipe": "c" * 64})

    assert current_original_files(changed, manifest.parent) is None
    assert (manifest.parent / "audio.conf").read_bytes() == b"source settings"


def test_invalid_new_source_keeps_saved_originals(tmp_path: Path) -> None:
    destination = tmp_path / "originals"
    save_original_files(
        "example", {"audio.conf": b"saved"}, destination, acquisition_recipe="a" * 64
    )

    with pytest.raises(SystemExit, match="nonempty"):
        save_original_files(
            "example", {"audio.conf": b""}, destination, acquisition_recipe="b" * 64
        )

    assert (destination / "audio.conf").read_bytes() == b"saved"
    assert (
        json.loads((destination / "manifest.json").read_bytes())["acquisition_recipe"] == "a" * 64
    )
