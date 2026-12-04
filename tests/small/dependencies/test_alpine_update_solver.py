# SPDX-License-Identifier: GPL-2.0-only
"""Exercise replacement policy with a controlled native APK peer."""

from __future__ import annotations

from dataclasses import dataclass
from typing import TYPE_CHECKING, cast

import pytest
from fplinux_cli.dependencies import alpine_update_solver as solver
from fplinux_cli.dependencies.alpine_update_inventory import LockedApk
from fplinux_cli.reporting.run import RunReporter

if TYPE_CHECKING:
    from collections.abc import Sequence
    from pathlib import Path

    from fplinux_cli.dependencies.alpine_update_apk import ApkSandbox

BASE = "https://dl-cdn.alpinelinux.org/alpine/v3.24/main/armv7"


def package(name: str) -> LockedApk:
    return LockedApk(f"{BASE}/{name}-1-r0.apk", name, "1-r0", "armv7", "main", "v3.24", ())


@dataclass
class ApkPeer:
    """Control package availability and dependency compatibility separately."""

    root: Path
    blocked: bool = False

    def index(self, branch: str, arch: str, repository: str) -> bytes:
        """Expose the current index, not the older exact Expat artifact."""
        assert (branch, arch, repository) == ("v3.24", "armv7", "main")
        # expat's reachable old file is no longer indexed. The optional
        # zstd-doc peer is indexed but changing it does not fix the conflict.
        return (
            b"P:zstd\nV:2-r0\n"
            b"\nP:zstd-dev\nV:2-r0\no:zstd\n"
            b"\nP:zstd-doc\nV:2-r0\no:zstd\n"
            b"\nP:libexpat\nV:2-r0\no:expat\n"
        )

    def newer(self, arch: str, old: str, new: str) -> bool:
        """Recognize the fixture's one candidate transition."""
        assert arch == "armv7"
        return (old, new) == ("1-r0", "2-r0")

    def candidate(self, branch: str, arch: str, repository: str, name: str, version: str) -> Path:
        """Name the verified artifacts represented by the peer."""
        assert (branch, arch, repository) == ("v3.24", "armv7", "main")
        assert name != "libexpat"
        return self.root / f"{name}-{version}.apk"

    def solves(self, arch: str, packages: Sequence[Path], *, base: bool) -> bool:
        """Require an exact compatible pair, without requiring the docs update."""
        assert arch == "armv7"
        assert not base
        names = {path.name for path in packages}
        assert "libexpat-1-r0.apk" in names
        return not self.blocked and {"zstd-dev-2-r0.apk", "zstd-2-r0.apk"} <= names


@pytest.mark.parametrize("incompatible", [False, True])
def test_replace_only_missing_package_and_required_split_peer(
    tmp_path: Path,
    incompatible: bool,  # noqa: FBT001 -- pytest parameter.
) -> None:
    names = ("zstd", "zstd-dev", "zstd-doc", "libexpat")
    selected_packages = tuple(package(name) for name in names)
    packages = {item.url: item for item in selected_packages}
    exact = {
        item.url: None if item.name == "zstd-dev" else tmp_path / item.filename
        for item in selected_packages
    }
    apk = cast("ApkSandbox", ApkPeer(tmp_path, blocked=incompatible))
    groups = [solver._Group("test sysroot", "armv7", tuple(packages), base=False)]  # noqa: SLF001
    if incompatible:
        with pytest.raises(ValueError, match="test sysroot: no compatible same-branch APK set"):
            solver._select(apk, packages, exact, groups)  # noqa: SLF001
        return
    picked = solver._select(apk, packages, exact, groups)  # noqa: SLF001
    assert {packages[url].name: candidate.path.name for url, candidate in picked.items()} == {
        "zstd": "zstd-2-r0.apk",
        "zstd-dev": "zstd-dev-2-r0.apk",
    }


def test_reachable_exact_pins_do_not_need_signed_index_or_sandbox(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    item = package("libexpat")
    monkeypatch.setattr(solver, "locked_apks", lambda _root: {item.url: item})
    monkeypatch.setattr(
        solver, "acquire_exact_apk", lambda _package, _cache, destination: destination
    )
    monkeypatch.setattr(solver, "apk_sandbox", lambda *_args: pytest.fail("unexpected apk call"))
    reporter = RunReporter.create(
        "dependencies", target=None, verbose=False, selected_data_root=tmp_path
    )
    assert solver.resolve_apk_updates(tmp_path, tmp_path, tmp_path, reporter) == ({}, {})


def test_acquisition_failure_is_not_treated_as_missing(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    item = package("libexpat")
    monkeypatch.setattr(solver, "locked_apks", lambda _root: {item.url: item})
    monkeypatch.setattr(solver, "apk_sandbox", lambda *_args: pytest.fail("unexpected apk call"))

    def unavailable(*_args: object) -> None:
        message = "network unavailable"
        raise OSError(message)

    monkeypatch.setattr(solver, "acquire_exact_apk", unavailable)
    reporter = RunReporter.create(
        "dependencies", target=None, verbose=False, selected_data_root=tmp_path
    )
    with pytest.raises(OSError, match="network unavailable"):
        solver.resolve_apk_updates(tmp_path, tmp_path, tmp_path, reporter)
