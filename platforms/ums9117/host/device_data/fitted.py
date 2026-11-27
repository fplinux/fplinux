# SPDX-License-Identifier: GPL-2.0-only
"""Compose fitted device-data groups from admitted physical partitions."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.device_data.audio_profile import AUDIO_RECORD_SIZES, prepare_headset_gain_profile
from fplinux_cli.device_data.formats import (
    DeviceDataPreparation,
    PhysicalNand,
    fixed_nv_records,
)
from fplinux_cli.device_data.partitions import discover_partitions

from platforms.ums9117.host.device_data.bluetooth_firmware import (
    DOWNLOADED_NV_PARTITION_ID,
    NV_FILES,
    PROTECT_NV_PARTITION_ID,
    REQUIRED_BLUETOOTH_PARTITIONS,
    prepare_bluetooth_from_records,
)
from platforms.ums9117.host.device_data.fm_radio import FM_RECORD_SIZES, prepare_fm_config

if TYPE_CHECKING:
    from collections.abc import Mapping

    from fplinux_cli.device_data.formats import AudioProfileContext, PreparedGroup


def prepare_fitted_data(
    nand: PhysicalNand, *, prefix: str, audio: AudioProfileContext
) -> DeviceDataPreparation:
    """Discover the required partitions and prepare the declared fitted data."""
    return prepare_from_partitions(
        nand,
        discover_partitions(nand, REQUIRED_BLUETOOTH_PARTITIONS).extents,
        prefix=prefix,
        audio=audio,
    )


def prepare_from_partitions(
    nand: PhysicalNand,
    partitions: dict[int, tuple[int, int]],
    *,
    prefix: str,
    audio: AudioProfileContext,
) -> DeviceDataPreparation:
    """Prepare shared fitted groups from one parse of each fixed-NV copy."""
    downloaded, protected = read_fixed_records(nand, partitions)
    bluetooth = prepare_bluetooth_from_records(
        nand,
        partitions,
        prefix=prefix,
        downloaded=downloaded,
        protected=protected,
    )
    return compose_fitted_groups(downloaded, protected, bluetooth, prefix=prefix, audio=audio)


def read_fixed_records(
    nand: PhysicalNand, partitions: dict[int, tuple[int, int]]
) -> tuple[dict[int, bytes], dict[int, bytes]]:
    """Read both fixed copies with all Bluetooth, audio and FM records required."""
    required_sizes = {
        **{identifier: size for identifier, (_filename, size) in NV_FILES.items()},
        **AUDIO_RECORD_SIZES,
        **FM_RECORD_SIZES,
    }
    downloaded = fixed_nv_records(
        nand.partition_bytes(partitions[DOWNLOADED_NV_PARTITION_ID]),
        required_sizes,
    )
    protected = fixed_nv_records(
        nand.partition_bytes(partitions[PROTECT_NV_PARTITION_ID]),
        required_sizes,
    )
    return downloaded, protected


def compose_fitted_groups(
    downloaded: Mapping[int, bytes],
    protected: Mapping[int, bytes],
    bluetooth: PreparedGroup,
    *,
    prefix: str,
    audio: AudioProfileContext,
) -> DeviceDataPreparation:
    """Compose audio and FM alongside the caller's selected Bluetooth data."""
    audio_profile = prepare_headset_gain_profile(
        downloaded,
        protected,
        prefix=prefix,
        machine_compatible=audio.machine_compatible,
        speaker_vibration=audio.speaker_vibration,
        speaker_from_headphones=audio.speaker_from_headphones,
        headfree_headphones_only=audio.headfree_headphones_only,
    )
    fm_radio = prepare_fm_config(downloaded, protected, prefix=prefix)
    return DeviceDataPreparation(
        groups={"bluetooth": bluetooth, "audio-profile": audio_profile, "fm-radio": fm_radio}
    )
