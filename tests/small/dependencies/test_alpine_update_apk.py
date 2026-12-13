# SPDX-License-Identifier: GPL-2.0-only
"""Behavior at the native APK sandbox error and trust boundaries."""

from __future__ import annotations

import io
import subprocess
import tarfile
from typing import TYPE_CHECKING
from unittest.mock import Mock

import pytest
from fplinux_cli.dependencies import alpine_update_apk as native

if TYPE_CHECKING:
    from pathlib import Path


def _sandbox(tmp_path: Path) -> native.ApkSandbox:
    return native.ApkSandbox(tmp_path, tmp_path, tmp_path, Mock(), "kern")


def _index_bytes() -> bytes:
    result = io.BytesIO()
    with tarfile.open(fileobj=result, mode="w:gz") as archive:
        data = b"P:example\nV:1.0-r0\n"
        member = tarfile.TarInfo("APKINDEX")
        member.size = len(data)
        archive.addfile(member, io.BytesIO(data))
    return result.getvalue()


def test_index_rejects_failed_native_authentication(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    sandbox = _sandbox(tmp_path)
    monkeypatch.setattr(native, "_fetch_source", lambda _url: _index_bytes())
    monkeypatch.setattr(
        sandbox, "_run", lambda *_a, **_kw: subprocess.CompletedProcess([], 1, b"", b"UNTRUSTED")
    )
    with pytest.raises(ValueError, match="UNTRUSTED"):
        sandbox.index("v3.24", "armv7", "main")
    with pytest.raises(ValueError, match="authenticated index"):
        sandbox.candidate("v3.24", "armv7", "main", "example", "1.0-r0")


def test_index_rejects_warning_even_when_native_process_exits_zero(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    sandbox = _sandbox(tmp_path)
    monkeypatch.setattr(native, "_fetch_source", lambda _url: _index_bytes())
    monkeypatch.setattr(
        sandbox,
        "_run",
        lambda *_a, **_kw: subprocess.CompletedProcess([], 0, b"", b"WARNING: UNTRUSTED"),
    )
    with pytest.raises(ValueError, match="UNTRUSTED"):
        sandbox.index("v3.24", "armv7", "main")


def test_solve_only_classifies_actual_dependency_conflicts(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    sandbox = _sandbox(tmp_path)
    results = iter(
        [
            subprocess.CompletedProcess([], 3, b"", b"ERROR: unable to select packages:\n"),
            subprocess.CompletedProcess([], 99, b"", b"ERROR: Failed to open apk database\n"),
            subprocess.CompletedProcess(
                [], 2, b"", b"ERROR: bad signature\nERROR: unable to select packages:\n"
            ),
            subprocess.CompletedProcess([], 0, b"OK", b"WARNING: package was ignored\n"),
        ]
    )
    monkeypatch.setattr(sandbox, "_run", lambda *_a, **_kw: next(results))
    assert sandbox.solves("armv7", [], base=False) is False
    with pytest.raises(ValueError, match="Failed to open apk database"):
        sandbox.solves("armv7", [], base=False)
    with pytest.raises(ValueError, match="bad signature"):
        sandbox.solves("armv7", [], base=False)
    with pytest.raises(ValueError, match="package was ignored"):
        sandbox.solves("armv7", [], base=False)


def test_base_solve_matches_rootfs_package_manager_composition(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    sandbox = _sandbox(tmp_path)
    calls: list[list[str]] = []
    monkeypatch.setattr(native, "resolve_source", lambda *_args: Mock())
    monkeypatch.setattr(sandbox, "_extract", lambda *_args: None)

    def run(args: list[str], *, arch: str | None = None) -> subprocess.CompletedProcess[bytes]:
        del arch
        calls.append(list(args))
        return subprocess.CompletedProcess([], 0, b"", b"")

    monkeypatch.setattr(sandbox, "_run", run)
    assert sandbox.solves("armv7", [], base=True) is True
    assert calls[0][-2:] == ["del", "apk-tools"]
    assert "add" in calls[1]
    calls.clear()
    assert sandbox.solves("x86_64", [], base=True) is True
    assert all("del" not in call for call in calls)


def test_x86_base_requires_a_pinned_vendor_root(tmp_path: Path) -> None:
    with pytest.raises(ValueError, match="no pinned x86"):
        _sandbox(tmp_path).solves("x86", [], base=True)


def test_version_comparison_uses_native_result(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    sandbox = _sandbox(tmp_path)
    monkeypatch.setattr(
        sandbox, "_run", lambda *_a, **_kw: subprocess.CompletedProcess([], 0, b"<\n", b"")
    )
    assert sandbox.newer("armv7", "1.9-r0", "1.10-r0")
