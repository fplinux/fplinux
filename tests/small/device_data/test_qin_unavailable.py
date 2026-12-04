# SPDX-License-Identifier: GPL-2.0-only
"""Qin acquisition outcomes are cached separately from transport failures."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.device_data.cache import current_original_files, selected_original_preparation
from fplinux_cli.device_data.original_files import save_original_files
from fplinux_cli.device_data.prepare import DeviceDataSpec, DeviceDataTools, prepare_from_originals

from tests import ROOT

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.device_data.formats import AudioProfileContext

pytest_plugins = ("tests.small.xiaomi_qin_1s_plus.test_qin_data",)


def test_rejected_qin_audio_is_a_reusable_group_outcome(
    tmp_path: Path, qin_audio_originals: dict[str, bytes], qin_audio_context: AudioProfileContext
) -> None:
    """A complete but unsupported profile needs neither another read nor an audio file."""
    qin_audio_originals["vbc_eq"] = qin_audio_originals["vbc_eq"][:-1]
    files = [
        {"name": name, "locations": [["system", f"/{name}"]], "max_bytes": len(contents)}
        for name, contents in qin_audio_originals.items()
    ]
    spec = DeviceDataSpec(
        target="xiaomi-qin-1s-plus",
        parser=None,
        originals_parser=ROOT / "targets/xiaomi-qin-1s-plus/device-data/qin1splus_device_data.py",
        groups={
            "audio-profile": [
                {
                    "source": "qin1splus-audio-profile.bin",
                    "destination": "qin1splus-audio-profile.bin",
                }
            ]
        },
        required_groups=("audio-profile",),
        audio=qin_audio_context,
        preparation_recipe="b" * 64,
        emmc={"files": files, "acquisition_recipe": "a" * 64},
    )
    originals = tmp_path / "originals"
    save_original_files(spec.target, qin_audio_originals, originals, acquisition_recipe="a" * 64)
    source = current_original_files(spec, originals)
    assert source is not None
    destination = tmp_path / "phone"
    tools = DeviceDataTools()
    prepare_from_originals(spec, originals / "manifest.json", destination, tools, source=source)
    selected = selected_original_preparation(spec, tools, destination, source)
    assert selected is not None
    assert selected.groups == {}
    assert "truncated" in selected.unavailable["audio-profile"]
    assert not (destination / "groups/audio-profile/qin1splus-audio-profile.bin").exists()
