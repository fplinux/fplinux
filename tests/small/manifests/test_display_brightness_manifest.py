# SPDX-License-Identifier: GPL-2.0-only
"""Validate target brightness tables at the manifest boundary."""

from __future__ import annotations

import copy
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.manifests import targets


class DisplayBrightnessManifestTests:
    """Keep the selected raw levels valid for the runtime configuration."""

    def test_qin_table_preserves_backlight_and_levels(self) -> None:
        """The target manifest supplies the established Qin backlight scale."""
        table = targets.load_target("xiaomi-qin-1s-plus")["display_brightness"]
        assert table == {
            "backlight": "sprd_backlight",
            "levels": [0, 18, 36, 54, 72, 90, 108, 127, 169, 212, 255],
        }

    @pytest.mark.parametrize("maximum", [255, 65535], ids=["eight-bit", "sixteen-bit"])
    def test_raw_levels_above_six_bits_are_preserved(self, maximum: int) -> None:
        """Backlights with wider raw ranges retain their target-selected levels."""
        raw = common.load_toml(common.ROOT / "targets/xiaomi-qin-1s-plus/target.toml")
        raw["display_brightness"] = {"backlight": "screen", "levels": [*range(10), maximum]}
        with mock.patch.object(targets, "load_toml", return_value=raw):
            table = targets.load_target("xiaomi-qin-1s-plus")["display_brightness"]
        assert table == {"backlight": "screen", "levels": [*range(10), maximum]}

    @pytest.mark.parametrize(
        ("table", "error"),
        [
            ({"backlight": "../screen", "levels": list(range(11))}, "device name"),
            ({"backlight": "..", "levels": list(range(11))}, "device name"),
            ({"backlight": "screen", "levels": list(range(10))}, "exactly 11"),
            ({"backlight": "screen", "levels": [1, *range(2, 12)]}, "start at 0"),
            (
                {"backlight": "screen", "levels": [0, 1, 2, 3, 4, 5, 5, 7, 8, 9, 10]},
                "strictly ascend",
            ),
            ({"backlight": "screen", "levels": [*range(10), 65536]}, "integer in 0..65535"),
            (
                {"backlight": "screen", "levels": [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, True]},
                "integer in 0..65535",
            ),
        ],
        ids=[
            "device name-1",
            "device name-2",
            "exactly 11-3",
            "start at 0-4",
            "strictly ascend-5",
            "integer in 0..65535-6",
            "integer in 0..65535-7",
        ],
    )
    def test_invalid_table_is_rejected_by_target_loader(
        self, table: dict[str, object], error: str
    ) -> None:
        """Reject unsafe names and malformed or non-ascending raw values."""
        original = common.load_toml(common.ROOT / "targets/xiaomi-qin-1s-plus/target.toml")
        raw = copy.deepcopy(original)
        raw["display_brightness"] = table
        with (
            mock.patch.object(targets, "load_toml", return_value=raw),
            pytest.raises(SystemExit, match=error),
        ):
            targets.load_target("xiaomi-qin-1s-plus")

    def test_ums9117_rejects_manifest_brightness(self) -> None:
        """UMS9117 brightness belongs to the board device tree, not its manifest."""
        raw = common.load_toml(common.ROOT / "targets/nokia-ta1618/target.toml")
        raw["display_brightness"] = {"backlight": "screen", "levels": list(range(11))}
        with (
            mock.patch.object(targets, "load_toml", return_value=raw),
            pytest.raises(SystemExit, match="belongs in the board display device tree"),
        ):
            targets.load_target("nokia-ta1618")
