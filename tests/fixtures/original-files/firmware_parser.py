# SPDX-License-Identifier: GPL-2.0-only
"""Prepare controlled firmware groups from independently named test originals."""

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
    groups: dict[str, dict[str, bytes]] = {}
    for name, contents in originals.items():
        group, filename = name.split("--", 1)
        groups.setdefault(group, {})[filename] = contents
    return DeviceDataPreparation(
        {
            group: PreparedGroup(
                originals={f"{group}--{name}": contents for name, contents in files.items()},
                prepared=files,
            )
            for group, files in groups.items()
        }
    )
