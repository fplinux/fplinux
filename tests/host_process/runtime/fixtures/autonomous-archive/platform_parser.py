# SPDX-License-Identifier: GPL-2.0-only
"""Prepare controlled data using one module from the selected platform bundle."""

from fplinux_cli.device_data.formats import (
    AudioProfileContext,
    DeviceDataPreparation,
    PhysicalNand,
    PreparedGroup,
)

from platforms.ums9117.host.device_data import fm_radio
from platforms.ums9117.host.device_data.fitted import prepare_fitted_data


def prepare_device_data(
    nand: PhysicalNand, *, audio: AudioProfileContext
) -> DeviceDataPreparation:
    """Expose the selected platform module's bytes in the published phone data."""
    del audio
    radio = nand.main_bytes(0, 5)
    assert callable(prepare_fitted_data)
    token = vars(fm_radio)["ARCHIVE_TOKEN"]
    assert isinstance(token, bytes)
    return DeviceDataPreparation(
        groups={
            "bluetooth": PreparedGroup(
                originals={"radio-original.bin": radio}, prepared={"radio.bin": radio}
            ),
            "audio-profile": PreparedGroup(
                originals={"audio-original.bin": token},
                prepared={"audio.bin": token},
            ),
            "fm-radio": PreparedGroup(
                originals={"fm-original.bin": b"fm"}, prepared={"fm.bin": b"fm"}
            ),
        }
    )
