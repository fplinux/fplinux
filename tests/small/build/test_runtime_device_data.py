# SPDX-License-Identifier: GPL-2.0-only
"""Verify the build-time selection of runtime phone-data descriptors."""

from __future__ import annotations

import json
from pathlib import Path
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.build.runtime import device_data_descriptor
from fplinux_cli.runtime.bundle import validate_device_data
from fplinux_cli.runtime.phone_data import device_data_spec

if TYPE_CHECKING:
    from typing import Any


@pytest.fixture
def ram_phone() -> dict[str, Any]:
    """Supply a RAM target with a NAND source and an audio group to prepare."""
    return {
        "platform": "ums9117",
        "linux": {"root": {"kind": "initramfs"}},
        "audio_policy": {
            "speaker_vibration": False,
            "speaker_from_headphones": True,
            "headfree_headphones_only": False,
            "outputs": ["headphones", "speaker"],
        },
        "nand": {"raw_device": "/dev/raw-nand"},
        "device_data": {
            "parser": "example_device_data.py",
            "groups": {
                "audio-profile": [
                    {"source": "audio.bin", "destination": "fplinux/audio.bin", "size": 788}
                ]
            },
        },
    }


def test_ram_phone_descriptor_records_required_data_and_audio_policy(
    ram_phone: dict[str, Any],
) -> None:
    assert device_data_descriptor("example-phone", ram_phone) == {
        "parser": "targets/example-phone/example_device_data.py",
        "originals_parser": None,
        "groups": {
            "audio-profile": [
                {"source": "audio.bin", "destination": "fplinux/audio.bin", "size": 788}
            ]
        },
        "required_groups": ["audio-profile"],
        "fitted": False,
        "audio_policy": {
            "speaker_vibration": False,
            "speaker_from_headphones": True,
            "headfree_headphones_only": False,
            "outputs": ["headphones", "speaker"],
        },
        "ecc_module": None,
    }


@pytest.mark.parametrize("fitted", [False, True])
def test_descriptor_records_fitted_policy_required_by_runtime(
    ram_phone: dict[str, Any], *, fitted: bool
) -> None:
    if fitted:
        ram_phone["device_data"]["fitted_prefix"] = "example"
    descriptor = device_data_descriptor("example-phone", ram_phone)
    assert descriptor is not None
    descriptor["preparation_recipe"] = "a" * 64
    descriptor["marlin2_features"] = None

    validated = validate_device_data(descriptor)
    assert validated is not None
    assert validated["fitted"] is fitted
    del descriptor["fitted"]
    with pytest.raises(SystemExit, match="device data must contain exactly"):
        validate_device_data(descriptor)


def test_audio_outputs_survive_json_and_reach_the_runtime_preparer(
    ram_phone: dict[str, Any],
) -> None:
    descriptor = device_data_descriptor("example-phone", ram_phone)
    assert descriptor is not None
    descriptor["preparation_recipe"] = "a" * 64
    descriptor["marlin2_features"] = None
    validated = validate_device_data(json.loads(json.dumps(descriptor)))
    runtime = {
        "target": "example-phone",
        "identity": {"target": {"compatible": "example,phone"}},
        "device_data": validated,
        "nand": ram_phone["nand"],
        "emmc": None,
    }

    spec = device_data_spec(Path("/bundle"), runtime)

    assert spec is not None
    assert spec.audio.outputs == ("headphones", "speaker")
    assert isinstance(spec.audio.outputs, tuple)


def test_runtime_policy_rejects_missing_outputs(ram_phone: dict[str, Any]) -> None:
    descriptor = device_data_descriptor("example-phone", ram_phone)
    assert descriptor is not None
    descriptor["preparation_recipe"] = "a" * 64
    descriptor["marlin2_features"] = None
    del descriptor["audio_policy"]["outputs"]
    with pytest.raises(ValueError, match="must contain exactly"):
        validate_device_data(descriptor)


@pytest.mark.parametrize(
    ("section", "replacement"),
    [
        pytest.param("linux", {"root": {"kind": "external"}}, id="external-root"),
        pytest.param(
            "device_data",
            {"parser": "example_device_data.py", "groups": {}},
            id="no-data-groups",
        ),
        pytest.param("nand", None, id="no-data-source"),
    ],
)
def test_phone_missing_a_preparation_prerequisite_has_no_descriptor(
    ram_phone: dict[str, Any], section: str, replacement: dict[str, object] | None
) -> None:
    assert device_data_descriptor("example-phone", {**ram_phone, section: replacement}) is None
