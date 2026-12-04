# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001
"""Prepare UNIWA V1000 playback and internal radio data from its NAND backup."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.device_data.formats import DeviceDataPreparation, prepare_group
from fplinux_cli.device_data.partitions import discover_partitions

from platforms.ums9117.host.device_data.bluetooth_firmware import (
    CM4_PARTITION_ID,
    NV_FILES,
    REQUIRED_BLUETOOTH_PARTITIONS,
    RUNNING_NV_PARTITION_ID,
    prepare_bluetooth_from_settings,
)
from platforms.ums9117.host.device_data.cm4 import cm4_image
from platforms.ums9117.host.device_data.fitted import prepare_fixed_group, read_fixed_records
from platforms.ums9117.host.device_data.running_nv import read_running_nv_record

if TYPE_CHECKING:
    from fplinux_cli.device_data.formats import (
        AudioProfileContext,
        PhysicalNand,
        PreparedGroup,
    )

_RUNNING_NV_VIRTUAL_BLOCKS = 40
_PREFIX = "uniwa-v1000-4g"


def prepare_device_data(
    nand: PhysicalNand, *, audio: AudioProfileContext
) -> DeviceDataPreparation:
    """Retain matching calibration and the indexed current Bluetooth identity."""
    result = DeviceDataPreparation({})
    prepare_group(
        result, "audio-profile", lambda: prepare_fixed_group(nand, _PREFIX, audio, fm=False)
    )
    prepare_group(result, "fm-radio", lambda: prepare_fixed_group(nand, _PREFIX, audio, fm=True))
    prepare_group(result, "bluetooth", lambda: _prepare_bluetooth(nand))
    return result


def _prepare_bluetooth(nand: PhysicalNand) -> PreparedGroup:
    partitions = discover_partitions(nand, REQUIRED_BLUETOOTH_PARTITIONS).extents
    downloaded, protected = read_fixed_records(
        nand, partitions, {identifier: size for identifier, (_, size) in NV_FILES.items()}
    )
    current = {}
    for identifier, (_filename, size) in NV_FILES.items():
        if downloaded[identifier] != protected[identifier]:
            raise ValueError(f"Bluetooth NV{identifier} differs between fixed copies")
        current[identifier] = read_running_nv_record(
            nand,
            partitions[RUNNING_NV_PARTITION_ID],
            identifier=identifier,
            size=size,
            virtual_blocks=_RUNNING_NV_VIRTUAL_BLOCKS,
        )
        if identifier != 401 and current[identifier] != downloaded[identifier]:
            raise ValueError(f"current Bluetooth NV{identifier} differs from fixed calibration")
    return prepare_bluetooth_from_settings(
        cm4_image(nand.partition_bytes(partitions[CM4_PARTITION_ID])), current, prefix=_PREFIX
    )
