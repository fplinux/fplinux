# SPDX-License-Identifier: GPL-2.0-only
"""Two independently imported source groups for preparation admission tests."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.device_data.formats import DeviceDataPreparation, PreparedGroup

if TYPE_CHECKING:
    from collections.abc import Mapping

    from fplinux_cli.device_data.formats import AudioProfileContext


def prepare_from_originals(
    originals: Mapping[str, bytes], *, audio: AudioProfileContext
) -> DeviceDataPreparation:
    del audio
    if set(originals) == {"radio.conf"}:
        return DeviceDataPreparation(
            {
                "wcn-firmware": PreparedGroup(
                    dict(originals), {"radio.bin": originals["radio.conf"]}
                )
            }
        )
    if set(originals) == {"audio.conf"}:
        return DeviceDataPreparation(
            {
                "audio-profile": PreparedGroup(
                    dict(originals), {"audio.bin": b"encoded:" + originals["audio.conf"]}
                )
            }
        )
    message = "unknown original"
    raise ValueError(message)
