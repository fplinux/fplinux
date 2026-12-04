# SPDX-License-Identifier: GPL-2.0-only
"""External builds select only receipt-admitted phone data."""

from __future__ import annotations

import json
from dataclasses import replace
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.device_data.inputs import capture_external_device_data
from fplinux_cli.device_data.original_files import save_original_files
from fplinux_cli.device_data.prepare import DeviceDataTools, prepare_from_originals

from tests.small.device_data.test_original_cache import (
    original_spec as original_spec,  # noqa: PLC0414 -- pytest fixture export.
)

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.device_data.inputs import FirmwareInput
    from fplinux_cli.device_data.prepare import DeviceDataSpec


@pytest.fixture
def prepared_store(tmp_path: Path, original_spec: DeviceDataSpec) -> Path:
    manifest = save_original_files(
        "example",
        {"audio.conf": b"source settings"},
        tmp_path / "originals",
        acquisition_recipe="a" * 64,
    )
    prepare_from_originals(original_spec, manifest, tmp_path / "phone", DeviceDataTools())
    return tmp_path


def test_external_selection_requires_current_receipts_and_output_bytes(
    prepared_store: Path, original_spec: DeviceDataSpec
) -> None:
    def capture(
        spec: DeviceDataSpec = original_spec,
    ) -> dict[str, tuple[FirmwareInput, ...]]:
        return capture_external_device_data(
            "example", spec.groups, root=prepared_store, spec=spec, tools=DeviceDataTools()
        )

    assert capture()["audio-profile"][0].contents == b"encoded:source settings"
    radio = prepared_store / "phone/groups/wcn-firmware"
    radio.mkdir()
    (radio / "radio.bin").write_bytes(b"radio")
    assert set(capture()) == {"audio-profile"}
    assert capture_external_device_data("example", original_spec.groups, root=prepared_store) == {}
    assert capture(replace(original_spec, preparation_recipe="c" * 64)) == {}
    assert original_spec.emmc is not None
    changed_reader = replace(
        original_spec, emmc={**original_spec.emmc, "acquisition_recipe": "c" * 64}
    )
    assert capture(changed_reader) == {}
    (prepared_store / "phone/groups/audio-profile/audio.bin").write_bytes(b"changed")
    assert capture() == {}


@pytest.mark.parametrize("version", [True, 0, 2])
def test_external_selection_rejects_non_v1_preparation_receipts(
    prepared_store: Path, original_spec: DeviceDataSpec, version: object
) -> None:
    receipt_path = prepared_store / "phone/receipt.json"
    receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    receipt["format_version"] = version
    receipt_path.write_text(json.dumps(receipt), encoding="utf-8")

    assert (
        capture_external_device_data(
            "example",
            original_spec.groups,
            root=prepared_store,
            spec=original_spec,
            tools=DeviceDataTools(),
        )
        == {}
    )
