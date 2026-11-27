# SPDX-License-Identifier: GPL-2.0-only
"""Alpine check receipts for package-declared project sources."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.quality.inputs import check_scope_closure_digest
from fplinux_cli.workspace.capture import WorkspaceFile, WorkspaceSnapshot

if TYPE_CHECKING:
    from pathlib import Path

    import pytest


def test_alpine_check_receipt_uses_captured_aport_declaration(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """The check follows captured package inputs, not a later checkout declaration."""
    checkout_aport = tmp_path / "alpine/aports/fixture"
    checkout_aport.mkdir(parents=True)
    (checkout_aport / "APKBUILD").write_text(
        "pkgname=fixture\n# fplinux-source: targets/demo/other.conf\n"
    )
    monkeypatch.chdir(tmp_path)

    def digest(selected: bytes, unrelated: bytes) -> str:
        snapshot = WorkspaceSnapshot(
            (
                WorkspaceFile(
                    "alpine/aports/fixture/APKBUILD",
                    b"pkgname=fixture\n# fplinux-source: targets/demo/selected.conf\n",
                    0o644,
                ),
                WorkspaceFile("targets/demo/selected.conf", selected, 0o644),
                WorkspaceFile("targets/demo/other.conf", unrelated, 0o644),
            ),
            "a" * 64,
        )
        return check_scope_closure_digest("alpine", snapshot)

    before = digest(b"selected\n", b"other\n")
    assert digest(b"selected\n", b"changed other\n") == before
    assert digest(b"changed selected\n", b"other\n") != before
