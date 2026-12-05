# SPDX-License-Identifier: GPL-2.0-only
"""Exercise shared Linux projection with reused panel components."""

from __future__ import annotations

from copy import deepcopy
from typing import TYPE_CHECKING

import pytest
from fplinux_cli import common
from fplinux_cli.build.display import shared_panel_projection
from fplinux_cli.build.kernel.prepare import linux_recipe_digest
from fplinux_cli.manifests import platforms, targets
from fplinux_cli.manifests.linux import LinuxTarget

from tests.fixtures.display import panel_profile as panel_profile  # noqa: PLC0414
from tests.fixtures.display import panel_root as panel_root  # noqa: PLC0414

if TYPE_CHECKING:
    from pathlib import Path
    from typing import Any


def test_shared_panels_reject_incompatible_profiles_with_same_compatible(
    panel_display: dict[str, Any],
) -> None:
    altered = deepcopy(panel_display)
    altered["panel"]["width"] = 129
    boards = (
        LinuxTarget("first", {"platform": "ums9117", "display": panel_display}, {}),
        LinuxTarget("second", {"platform": "ums9117", "display": altered}, {}),
    )
    with pytest.raises(SystemExit, match=r"conflicting UMS9117 panel.*fplinux,demo-panel"):
        shared_panel_projection(boards)


def test_shared_panel_projection_uses_captured_adapter_bytes(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    monkeypatch.setattr(common, "ROOT", tmp_path)
    source = "platforms/sample/build/display.py"
    adapter = tmp_path / source
    adapter.parent.mkdir(parents=True)
    adapter.write_text("raise RuntimeError('the live adapter should not be read')\n")
    captured = {
        source: (
            b"def shared_panel_projection(boards):\n"
            b"    return {'panel.h': boards[0].name.encode()}\n"
        )
    }
    boards = [LinuxTarget("sample-board", {"platform": "sample"}, {})]

    assert shared_panel_projection(boards, captured=captured) == {"panel.h": b"sample-board"}


def test_selected_linux_recipe_tracks_panel_commands_not_boot_font() -> None:
    target = targets.load_target("inoi-240-modern-4g")
    platform = platforms.load_platform("ums9117")
    source = common.load_toml(common.ROOT / "sources.lock.toml")[platform["linux"]["source_lock"]]
    baseline = linux_recipe_digest(source, "inoi-240-modern-4g", target, platform)

    changed = deepcopy(target)
    changed["display"]["panel"]["commands"][0]["command"] ^= 1
    assert linux_recipe_digest(source, "inoi-240-modern-4g", changed, platform) != baseline

    other_font = deepcopy(target)
    other_font["display"]["boot_font"] = "7x14"
    assert linux_recipe_digest(source, "inoi-240-modern-4g", other_font, platform) == baseline
