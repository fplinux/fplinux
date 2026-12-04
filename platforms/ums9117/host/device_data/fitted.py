# SPDX-License-Identifier: GPL-2.0-only
"""Compose fitted device-data groups from admitted physical partitions."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.device_data.audio_profile import (
    AUDIO_RECORD_SIZES,
    prepare_fixed_playback_profile,
)
from fplinux_cli.device_data.formats import (
    DeviceDataPreparation,
    PhysicalNand,
    fixed_nv_records,
    prepare_group,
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
    result = DeviceDataPreparation({})
    prepare_group(
        result, "audio-profile", lambda: prepare_fixed_group(nand, prefix, audio, fm=False)
    )
    prepare_group(result, "fm-radio", lambda: prepare_fixed_group(nand, prefix, audio, fm=True))

    def bluetooth() -> PreparedGroup:
        partitions = discover_partitions(nand, REQUIRED_BLUETOOTH_PARTITIONS).extents
        downloaded, protected = read_fixed_records(
            nand, partitions, {identifier: size for identifier, (_, size) in NV_FILES.items()}
        )
        return prepare_bluetooth_from_records(
            nand, partitions, prefix=prefix, downloaded=downloaded, protected=protected
        )

    prepare_group(result, "bluetooth", bluetooth)
    return result


def prepare_fixed_group(
    nand: PhysicalNand, prefix: str, audio: AudioProfileContext, *, fm: bool
) -> PreparedGroup:
    """Prepare audio or FM without requiring the other group's records or CM4."""
    requirements = {
        identifier: REQUIRED_BLUETOOTH_PARTITIONS[identifier]
        for identifier in (DOWNLOADED_NV_PARTITION_ID, PROTECT_NV_PARTITION_ID)
    }
    partitions = discover_partitions(nand, requirements).extents
    downloaded, protected = read_fixed_records(
        nand, partitions, FM_RECORD_SIZES if fm else AUDIO_RECORD_SIZES
    )
    if fm:
        return prepare_fm_config(downloaded, protected, prefix=prefix)
    return prepare_fixed_playback_profile(
        downloaded,
        protected,
        prefix=prefix,
        machine_compatible=audio.machine_compatible,
        outputs=audio.outputs,
        speaker_vibration=audio.speaker_vibration,
        speaker_from_headphones=audio.speaker_from_headphones,
        headfree_headphones_only=audio.headfree_headphones_only,
    )


def read_fixed_records(
    nand: PhysicalNand,
    partitions: dict[int, tuple[int, int]],
    required_sizes: Mapping[int, int],
) -> tuple[dict[int, bytes], dict[int, bytes]]:
    """Read both fixed copies with the selected group's required records."""
    downloaded = fixed_nv_records(
        nand.partition_bytes(partitions[DOWNLOADED_NV_PARTITION_ID]),
        required_sizes,
    )
    protected = fixed_nv_records(
        nand.partition_bytes(partitions[PROTECT_NV_PARTITION_ID]),
        required_sizes,
    )
    return downloaded, protected
