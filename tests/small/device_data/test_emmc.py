# SPDX-License-Identifier: GPL-2.0-only
"""Validate the selected originals before contacting the live eMMC reader."""

from __future__ import annotations

import pytest
from fplinux_cli.device_data.emmc import EmmcError, FileSelection, validate_file_selections


def test_file_selection_retains_priority_and_bounded_original_names() -> None:
    selected = validate_file_selections(
        [
            {
                "name": "audio_para",
                "locations": [
                    ["userdata", "/local/media/audio_para"],
                    ["system", "/etc/audio_para"],
                ],
                "max_bytes": 500000,
            }
        ]
    )
    assert selected == (
        FileSelection(
            "audio_para",
            (("userdata", "/local/media/audio_para"), ("system", "/etc/audio_para")),
            500000,
        ),
    )


@pytest.mark.parametrize(
    "location",
    [
        ["system", "/etc/../audio_para"],
        ["system", "etc/audio_para"],
        ["../system", "/etc/audio_para"],
    ],
)
def test_file_selection_rejects_unsafe_source_paths(location: list[str]) -> None:
    with pytest.raises(EmmcError, match="unsafe"):
        validate_file_selections([{"name": "audio", "locations": [location], "max_bytes": 12}])
