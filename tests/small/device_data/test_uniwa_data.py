# SPDX-License-Identifier: GPL-2.0-only
"""Target parser format selection with synthetic NAND pages and calibration."""

from __future__ import annotations

import importlib.util
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.device_data.formats import AudioProfileContext

from tests import ROOT
from tests.small.device_data.uniwa_fixtures import radio_nand

if TYPE_CHECKING:
    from types import ModuleType


@pytest.fixture
def audio_context() -> AudioProfileContext:
    """Use an explicit selected headphone-only Headfree policy."""
    return AudioProfileContext(
        machine_compatible=b"uniwa,v1000-4g",
        outputs=("headphones", "speaker"),
        speaker_vibration=False,
        speaker_from_headphones=False,
        headfree_headphones_only=True,
    )


@pytest.fixture
def uniwa_parser() -> ModuleType:
    """Load the actual target parser through its normal module specification."""
    path = ROOT / "targets/uniwa-v1000-4g/device-data/uniwa_device_data.py"
    spec = importlib.util.spec_from_file_location("uniwa_data_parser", path)
    if spec is None or spec.loader is None:
        message = "target parser source is unavailable"
        raise ImportError(message)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_indexed_current_identity_is_prepared_with_matching_fixed_calibration(
    uniwa_parser: ModuleType,
    audio_context: AudioProfileContext,
) -> None:
    """An older factory address cannot replace the indexed saved Bluetooth identity."""
    result = uniwa_parser.prepare_device_data(radio_nand(), audio=audio_context)
    bluetooth = result.groups["bluetooth"]

    assert bluetooth.prepared["uniwa-v1000-4g-bt-config.bin"] == b"current!"
    assert bluetooth.originals["uniwa-v1000-4g-bt-config.bin"] == b"current!"
    assert bluetooth.prepared["uniwa-v1000-4g-bt-sprd.bin"] == b"B" * 176
    assert bluetooth.prepared["uniwa-v1000-4g-bt-rf-config.bin"] == b"C" * 252
    assert result.groups["audio-profile"].prepared["uniwa-v1000-4g-audio-profile.bin"][54:66] == (
        bytes.fromhex("1a00 06 5a 52 4a 42 3a 32 2a 22 1a")
    )


def test_saved_radio_calibration_must_match_both_fixed_copies(
    uniwa_parser: ModuleType, audio_context: AudioProfileContext
) -> None:
    """A valid current calibration record cannot silently replace fitted calibration."""
    result = uniwa_parser.prepare_device_data(
        radio_nand(calibration_mismatch=True), audio=audio_context
    )
    assert "current Bluetooth NV402 differs" in result.unavailable["bluetooth"]
    assert {"audio-profile", "fm-radio"} <= result.groups.keys()


def test_conflicting_fixed_calibration_is_rejected_before_radio_preparation(
    uniwa_parser: ModuleType,
    audio_context: AudioProfileContext,
) -> None:
    """Current settings do not make disagreeing protected calibration admissible."""
    result = uniwa_parser.prepare_device_data(
        radio_nand(protected_mismatch=True), audio=audio_context
    )
    assert "Bluetooth NV404 differs between fixed copies" in result.unavailable["bluetooth"]
    assert {"audio-profile", "fm-radio"} <= result.groups.keys()


@pytest.mark.parametrize(
    ("damage", "unavailable", "available"),
    [
        ("bad_audio", "audio-profile", {"bluetooth", "fm-radio"}),
        ("bad_fm", "fm-radio", {"audio-profile", "bluetooth"}),
        ("bad_cm4", "bluetooth", {"audio-profile", "fm-radio"}),
    ],
)
def test_corrupt_group_keeps_independent_groups(
    uniwa_parser: ModuleType,
    audio_context: AudioProfileContext,
    damage: str,
    unavailable: str,
    available: set[str],
) -> None:
    result = uniwa_parser.prepare_device_data(radio_nand(**{damage: True}), audio=audio_context)
    assert set(result.unavailable) == {unavailable}
    assert set(result.groups) == available


def test_selected_identity_is_written_and_headfree_policy_is_required(
    uniwa_parser: ModuleType,
) -> None:
    """The parser uses its selected context while retaining route admission from fixed records."""
    context = AudioProfileContext(
        machine_compatible=b"example,phone",
        outputs=("headphones", "speaker"),
        speaker_vibration=False,
        speaker_from_headphones=False,
        headfree_headphones_only=True,
    )

    result = uniwa_parser.prepare_device_data(radio_nand(), audio=context)

    profile = result.groups["audio-profile"].prepared["uniwa-v1000-4g-audio-profile.bin"]
    assert profile[:32] == b"FPAUDIO\0example,phone" + b"\0" * 11
    assert profile[54:66] == bytes.fromhex("1a00 06 5a 52 4a 42 3a 32 2a 22 1a")
    integrated = AudioProfileContext(
        machine_compatible=b"example,phone",
        outputs=("headphones", "speaker"),
        speaker_vibration=False,
        speaker_from_headphones=False,
        headfree_headphones_only=False,
    )
    result = uniwa_parser.prepare_device_data(radio_nand(), audio=integrated)
    assert "Headfree does not select" in result.unavailable["audio-profile"]
    assert {"bluetooth", "fm-radio"} <= result.groups.keys()
