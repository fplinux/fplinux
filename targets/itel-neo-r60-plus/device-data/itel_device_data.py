# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001
"""Prepare fitted audio and external Marlin2 firmware from the itel IT9310 NAND."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.device_data.audio_profile import AUDIO_RECORD_SIZES, prepare_headset_gain_profile
from fplinux_cli.device_data.formats import (
    DeviceDataPreparation,
    fixed_nv_records,
)
from fplinux_cli.device_data.partitions import discover_partitions

from platforms.ums9117.host.device_data.marlin2 import (
    DOWNLOADED_NV,
    PROTECT_NV,
    RADIO_RECORD_SIZES,
    REQUIRED_PARTITIONS,
    RUNNING_NV,
    WCN_CODE,
    is_nonzero_unicast_mac,
    prepare_radio_calibration,
    prepare_radio_group,
    radio_image,
)
from platforms.ums9117.host.device_data.running_nv import read_running_nv_record

if TYPE_CHECKING:
    from fplinux_cli.device_data.formats import AudioProfileContext, PhysicalNand

_PREFIX = "itel-neo-r60-plus"
_RUNNING_NV_VIRTUAL_BLOCKS = 40
_RADIO_IDENTITY_SIZES = {401: 8, 416: 6}


def prepare_device_data(
    nand: PhysicalNand, *, audio: AudioProfileContext
) -> DeviceDataPreparation:
    """Use fitted audio, calibration and current radio addresses from the same handset."""
    partitions = discover_partitions(nand, REQUIRED_PARTITIONS).extents
    image = radio_image(nand, partitions[WCN_CODE])
    required_sizes = AUDIO_RECORD_SIZES | RADIO_RECORD_SIZES | _RADIO_IDENTITY_SIZES
    downloaded = fixed_nv_records(nand.partition_bytes(partitions[DOWNLOADED_NV]), required_sizes)
    protected = fixed_nv_records(nand.partition_bytes(partitions[PROTECT_NV]), required_sizes)
    calibration = prepare_radio_calibration(downloaded, protected)
    identity = {}
    for identifier, record_size in _RADIO_IDENTITY_SIZES.items():
        current = read_running_nv_record(
            nand,
            partitions[RUNNING_NV],
            identifier=identifier,
            size=record_size,
            virtual_blocks=_RUNNING_NV_VIRTUAL_BLOCKS,
        )
        if current != downloaded[identifier] or current != protected[identifier]:
            raise ValueError(f"RunningNV and fixed NV{identifier} disagree")
        identity[identifier] = current
    mac = identity[416]
    if not is_nonzero_unicast_mac(mac):
        message = "RunningNV Wi-Fi address must be nonzero unicast"
        raise ValueError(message)
    profile = prepare_headset_gain_profile(
        downloaded,
        protected,
        prefix=_PREFIX,
        machine_compatible=audio.machine_compatible,
        speaker_vibration=audio.speaker_vibration,
        speaker_from_headphones=audio.speaker_from_headphones,
        headfree_headphones_only=audio.headfree_headphones_only,
    )
    radio = prepare_radio_group(
        image, calibration, downloaded, mac=mac, bluetooth_settings=identity[401], prefix=_PREFIX
    )
    return DeviceDataPreparation(groups={"audio-profile": profile, "wcn-firmware": radio})
