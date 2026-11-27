# SPDX-License-Identifier: GPL-2.0-only
"""Keep loader license notices with the selected Linux archive assets."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest
from fplinux_cli import common
from fplinux_cli.build.host_tools import linux_host
from fplinux_cli.packaging import autonomous
from fplinux_cli.packaging.autonomous import HostPayloads

if TYPE_CHECKING:
    from pathlib import Path


@pytest.mark.parametrize(
    ("asset_license", "tool_license", "included"),
    [
        ("GPL-2.0-only", "GPL-2.0-only", False),
        ("Unlicense", "GPL-2.0-only", True),
        ("GPL-2.0-only", "Unlicense", True),
    ],
)
def test_linux_archive_includes_selected_loader_license(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    asset_license: str,
    tool_license: str,
    *,
    included: bool,
) -> None:
    notice = tmp_path / "LICENSES/Unlicense.txt"
    notice.parent.mkdir()
    notice.write_bytes(b"loader license\n")
    monkeypatch.setattr(common, "ROOT", tmp_path)
    monkeypatch.setattr(linux_host, "prepare_linux_host", lambda **_kwargs: {})
    monkeypatch.setattr(
        autonomous,
        "load_platform",
        lambda _platform: {
            "host": {
                "runtime_tools": {"loader": "selected"},
                "tools": [
                    {"name": "selected", "source_lock": "selected"},
                    {"name": "other", "source_lock": "other"},
                ],
            }
        },
    )
    (tmp_path / "sources.lock.toml").write_text(
        f'[selected]\nlicense = "{tool_license}"\n[other]\nlicense = "Unlicense"\n'
    )
    config = {
        "platform": "another-platform",
        "loader_assets": [{"license": asset_license}],
    }
    runtime = {"device_data": None}

    payload = HostPayloads(tmp_path, jobs=1).project(config, host="linux", runtime=runtime)

    assert payload.files == (
        {"licenses/host-tools/Unlicense.txt": b"loader license\n"} if included else {}
    )
