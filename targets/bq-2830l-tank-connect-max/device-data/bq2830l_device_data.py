# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001
"""Prepare the BQ 2830L playback profile and fitted external-radio inputs."""

from __future__ import annotations

import struct
from typing import TYPE_CHECKING

from fplinux_cli.device_data.audio_profile import (
    AUDIO_RECORD_SIZES,
    prepare_fixed_playback_profile,
)
from fplinux_cli.device_data.formats import (
    DeviceDataPreparation,
    PhysicalNand,
    fixed_nv_records,
    nv_checksum,
    prepare_group,
    redundant_vbm_partitions,
)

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
    from collections.abc import Mapping

    from fplinux_cli.device_data.formats import AudioProfileContext, PreparedGroup

_VBM_COPY_OFFSETS = (0x7FC0000, 0x7FE0000)
_PREFIX = "bq-2830l-tank-connect-max"
_RUNNING_NV_HEADER = struct.Struct("<HHHHI")
_RUNNING_NV_SHORT_SLOT_BYTES = 32
_RUNNING_NV_VIRTUAL_BLOCKS = 40


def prepare_radio_mac(partition: bytes) -> bytes:
    """Require one saved nonzero unicast address among admitted short NV records.

    Physical positions do not establish which stored copy is active. All
    checksum-valid ordinary address records must agree.
    """
    addresses: set[bytes] = set()
    record_bytes = _RUNNING_NV_HEADER.size + 6
    for start in range(0, len(partition) - record_bytes + 1, _RUNNING_NV_SHORT_SLOT_BYTES):
        header_checksum, data_checksum, identifier, length, kind = _RUNNING_NV_HEADER.unpack_from(
            partition, start
        )
        if (identifier, length, kind) != (416, 6, 1):
            continue
        header = partition[start + 4 : start + _RUNNING_NV_HEADER.size]
        if header_checksum != nv_checksum(header):
            continue
        address = partition[start + _RUNNING_NV_HEADER.size : start + record_bytes]
        if data_checksum != nv_checksum(address) or not is_nonzero_unicast_mac(address):
            continue
        addresses.add(address)
    if not addresses:
        message = "no checksum-valid nonzero unicast RunningNV Wi-Fi address"
        raise ValueError(message)
    if len(addresses) != 1:
        message = "ambiguous RunningNV Wi-Fi addresses"
        raise ValueError(message)
    return next(iter(addresses))


def _prepare_radio_firmware(
    image: bytes,
    running: bytes,
    downloaded: Mapping[int, bytes],
    protected: Mapping[int, bytes],
    *,
    bluetooth_settings: bytes,
) -> PreparedGroup:
    calibration = prepare_radio_calibration(downloaded, protected)
    mac = prepare_radio_mac(running)
    return prepare_radio_group(
        image,
        calibration,
        downloaded,
        mac=mac,
        bluetooth_settings=bluetooth_settings,
        prefix=_PREFIX,
    )


def prepare_device_data(
    nand: PhysicalNand, *, audio: AudioProfileContext
) -> DeviceDataPreparation:
    """Retain matching fixed data, saved Wi-Fi identity and current Bluetooth settings."""
    result = DeviceDataPreparation({})

    def profile() -> PreparedGroup:
        requirements = {key: REQUIRED_PARTITIONS[key] for key in (DOWNLOADED_NV, PROTECT_NV)}
        partitions = redundant_vbm_partitions(nand, _VBM_COPY_OFFSETS, requirements)
        downloaded = fixed_nv_records(
            nand.partition_bytes(partitions[DOWNLOADED_NV]), AUDIO_RECORD_SIZES
        )
        protected = fixed_nv_records(
            nand.partition_bytes(partitions[PROTECT_NV]), AUDIO_RECORD_SIZES
        )
        return prepare_fixed_playback_profile(
            downloaded,
            protected,
            prefix=_PREFIX,
            machine_compatible=audio.machine_compatible,
            outputs=audio.outputs,
            speaker_vibration=audio.speaker_vibration,
            speaker_from_headphones=audio.speaker_from_headphones,
            headfree_headphones_only=audio.headfree_headphones_only,
        )

    def radio() -> PreparedGroup:
        partitions = redundant_vbm_partitions(nand, _VBM_COPY_OFFSETS, REQUIRED_PARTITIONS)
        downloaded = fixed_nv_records(
            nand.partition_bytes(partitions[DOWNLOADED_NV]), RADIO_RECORD_SIZES
        )
        protected = fixed_nv_records(
            nand.partition_bytes(partitions[PROTECT_NV]), RADIO_RECORD_SIZES
        )
        bluetooth_settings = read_running_nv_record(
            nand,
            partitions[RUNNING_NV],
            identifier=401,
            size=8,
            virtual_blocks=_RUNNING_NV_VIRTUAL_BLOCKS,
        )
        return _prepare_radio_firmware(
            radio_image(nand, partitions[WCN_CODE]),
            nand.partition_bytes(partitions[RUNNING_NV]),
            downloaded,
            protected,
            bluetooth_settings=bluetooth_settings,
        )

    prepare_group(result, "audio-profile", profile)
    prepare_group(result, "wcn-firmware", radio)
    return result
