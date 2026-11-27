# SPDX-License-Identifier: GPL-2.0-only
"""Exercise shared Linux projection with reused panel components."""

from __future__ import annotations

from copy import deepcopy
from typing import TYPE_CHECKING

import pytest
from fplinux_cli import common
from fplinux_cli.build.display import shared_panel_projection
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
