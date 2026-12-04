# SPDX-License-Identifier: GPL-2.0-only
"""Exercise update publication without network access or an installed environment."""

from __future__ import annotations

import sys
from contextlib import nullcontext
from types import ModuleType, SimpleNamespace
from typing import TYPE_CHECKING

import pytest
from fplinux_cli import common
from fplinux_cli.dependencies import alpine_update

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture
def update_checkout(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    root = tmp_path / "checkout"
    root.mkdir()
    for name in (
        "alpine.lock.toml",
        "environment.lock.toml",
        "sources.lock.toml",
        "linux-host.lock.toml",
    ):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(f"original {name}\n")
    monkeypatch.setattr(common, "ROOT", root)
    monkeypatch.setattr(alpine_update, "data_root", lambda _root: tmp_path / "data")
    monkeypatch.setattr(alpine_update, "_tomlkit", lambda _root, _cache: nullcontext())
    monkeypatch.setattr(alpine_update, "_validate", lambda _root: None)
    replacement = SimpleNamespace(url="https://example/new.apk", version="2-r0")
    solver = ModuleType("fplinux_cli.dependencies.alpine_update_solver")
    solver.__dict__["resolve_apk_updates"] = lambda _root, _cache, _workspace, _reporter: (
        {"https://example/old.apk": replacement},
        {},
    )
    locks = ModuleType("fplinux_cli.dependencies.alpine_update_locks")
    locks.__dict__["project_apk_replacements"] = lambda _root, _replacements: {
        "alpine.lock.toml": b"updated alpine\n",
        "sources.lock.toml": b"updated sources\n",
    }
    sources = ModuleType("fplinux_cli.dependencies.alpine_update_sources")
    sources.__dict__["project_coupled_updates"] = (
        lambda _root, _replacements, _origins, files, fetch: files  # noqa: ARG005
    )
    monkeypatch.setitem(sys.modules, solver.__name__, solver)
    monkeypatch.setitem(sys.modules, locks.__name__, locks)
    monkeypatch.setitem(sys.modules, sources.__name__, sources)
    return root


@pytest.mark.parametrize("apply", [False, True])
def test_preview_and_apply_report_projected_changes(
    update_checkout: Path,
    capsys: pytest.CaptureFixture[str],
    apply: bool,  # noqa: FBT001
) -> None:
    alpine_update.update_alpine(apply=apply)
    output = capsys.readouterr()
    assert "2-r0" in output.out
    assert "-original alpine.lock.toml" in output.out
    assert "+updated alpine" in output.out
    assert ("Applied locally." in output.out) is apply
    assert ("Preview only;" in output.out) is not apply
    expected = "updated alpine\n" if apply else "original alpine.lock.toml\n"
    assert (update_checkout / "alpine.lock.toml").read_text() == expected
    assert "not been project-tested" in output.err


def test_apply_rejects_changed_input_before_any_write(
    update_checkout: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    def validate(_root: Path) -> None:
        (update_checkout / "linux-host.lock.toml").write_text("concurrent edit\n")

    monkeypatch.setattr(alpine_update, "_validate", validate)
    with pytest.raises(SystemExit, match="input changed"):
        alpine_update.update_alpine(apply=True)
    assert (update_checkout / "alpine.lock.toml").read_text() == "original alpine.lock.toml\n"
    assert (update_checkout / "linux-host.lock.toml").read_text() == "concurrent edit\n"


def test_apply_validation_failure_does_not_write(
    update_checkout: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    def validate(_root: Path) -> None:
        common.fail("invalid projection")

    monkeypatch.setattr(alpine_update, "_validate", validate)
    with pytest.raises(SystemExit, match="invalid projection"):
        alpine_update.update_alpine(apply=True)
    assert "+updated alpine" not in capsys.readouterr().out
    assert (update_checkout / "alpine.lock.toml").read_text() == "original alpine.lock.toml\n"


def test_apply_rejects_mode_change(update_checkout: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    def validate(_root: Path) -> None:
        (update_checkout / "linux-host.lock.toml").chmod(0o600)

    monkeypatch.setattr(alpine_update, "_validate", validate)
    with pytest.raises(SystemExit, match="input changed"):
        alpine_update.update_alpine(apply=True)
    assert (update_checkout / "alpine.lock.toml").read_text() == "original alpine.lock.toml\n"


def test_late_write_failure_restores_previous_files(
    update_checkout: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    replace = common.replace_file_atomically

    def fail_second(path: Path, contents: bytes, mode: int, *, sync: bool = True) -> None:
        if path.name == "alpine.lock.toml" and contents == b"updated alpine\n":
            output = capsys.readouterr()
            assert "+updated alpine" in output.out
            assert "not been project-tested" in output.err
            assert "Applied locally." not in output.out
        if path.name == "sources.lock.toml":
            message = "write failed"
            raise OSError(message)
        replace(path, contents, mode, sync=sync)

    monkeypatch.setattr(common, "replace_file_atomically", fail_second)
    with pytest.raises(OSError, match="write failed"):
        alpine_update.update_alpine(apply=True)
    assert "Applied locally." not in capsys.readouterr().out
    assert (update_checkout / "alpine.lock.toml").read_text() == "original alpine.lock.toml\n"
    assert (update_checkout / "sources.lock.toml").read_text() == "original sources.lock.toml\n"
