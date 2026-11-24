# SPDX-License-Identifier: GPL-2.0-only
"""Inspect the final release association and its actual ZIP and transport bytes."""

from __future__ import annotations

import hashlib
import json
import shutil
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.cli.inspect import inspect_archive, inspect_distribution
from fplinux_cli.packaging import card_kit, distribution

from tests.distribution_support import (
    RELEASE_ID,
    SELECTIONS,
    json_bytes,
    read_zip,
    write_release,
    write_transport,
    write_zip,
)

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture(scope="module")
def assets(tmp_path_factory: pytest.TempPathFactory) -> Path:
    """Assemble one complete reference release for both inspection boundaries."""
    root = tmp_path_factory.mktemp("distribution")
    packages = root / "packages"
    write_release(packages)
    transport = root / "transport"
    write_transport(transport)
    output = root / "final"
    distribution.attach_inputs(packages, transport, output, expected_matrix=SELECTIONS)
    return output


@pytest.fixture
def copied_distribution(assets: Path, tmp_path: Path) -> Path:
    """Isolate mutations that exercise the full release association."""
    destination = tmp_path / "final"
    shutil.copytree(assets, destination)
    return destination


@pytest.fixture
def runtime(assets: Path, tmp_path: Path) -> Path:
    """Copy only the host ZIP whose catalog or runtime mode the test changes."""
    name = f"FPLinux-linux-x64-{RELEASE_ID}.zip"
    destination = tmp_path / name
    shutil.copy2(assets / name, destination)
    return destination


@pytest.fixture
def source(assets: Path, tmp_path: Path) -> Path:
    """Copy just the corresponding-sources ZIP for its negative cases."""
    name = f"FPLinux-{RELEASE_ID}-sources.zip"
    destination = tmp_path / name
    shutil.copy2(assets / name, destination)
    return destination


def test_source_and_final_release_inspection_verify_pairing(
    assets: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    inspect_archive(assets / f"FPLinux-{RELEASE_ID}-sources.zip")
    assert "kind: corresponding-sources" in capsys.readouterr().out
    inspect_distribution(assets)
    assert "2 host archives, 18 selections; corresponding sources and checksums: OK" in (
        capsys.readouterr().out
    )


def test_release_card_validation_uses_the_archived_catalog(
    assets: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    original = inspect_distribution(assets)
    monkeypatch.setattr(card_kit, "discover_profiles", lambda _target: ("default",))

    assert inspect_distribution(assets) == original


def test_release_rejects_changed_runtime_even_after_outer_checksums_are_replaced(
    copied_distribution: Path,
) -> None:
    runtime = copied_distribution / f"FPLinux-linux-x64-{RELEASE_ID}.zip"
    write_zip(runtime, {"README.txt": b"another runtime\n"}, set())
    (copied_distribution / "SHA256SUMS").write_text(
        "".join(
            f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}\n"
            for path in sorted(copied_distribution.iterdir())
            if path.name != "SHA256SUMS"
        )
    )
    with pytest.raises(SystemExit, match="pairing hash differs"):
        inspect_distribution(copied_distribution)


def test_universal_archive_rejects_a_nonexecutable_native_runtime(runtime: Path) -> None:
    files, modes = read_zip(runtime)
    files.pop("SHA256SUMS")
    executables = {name for name, mode in modes.items() if mode & 0o111}
    executables.remove("runtime/bin/python3.15")
    write_zip(runtime, files, executables)

    with pytest.raises(SystemExit, match=r"wrong executable mode: runtime/bin/python3\.15"):
        inspect_archive(runtime)


@pytest.mark.parametrize("member", ["card/layout.json", "card/apk-state.tar", "card/default-apps"])
def test_runtime_archive_rejects_an_incomplete_card_kit(runtime: Path, member: str) -> None:
    files, modes = read_zip(runtime)
    files.pop("SHA256SUMS")
    catalog = json.loads(files["targets.json"])
    del catalog["targets"]["nokia-ta1618"]["files"][member]
    files["targets.json"] = json_bytes(catalog)
    write_zip(runtime, files, {name for name, mode in modes.items() if mode & 0o111})

    with pytest.raises(
        SystemExit, match="release board has incomplete card installation files: nokia-ta1618"
    ):
        inspect_archive(runtime)


def test_runtime_archive_rejects_a_catalog_version_from_another_release(runtime: Path) -> None:
    files, modes = read_zip(runtime)
    files.pop("SHA256SUMS")
    catalog = json.loads(files["targets.json"])
    catalog["release_version"] = "1.0.1"
    files["targets.json"] = json_bytes(catalog)
    write_zip(runtime, files, {name for name, mode in modes.items() if mode & 0o111})

    with pytest.raises(SystemExit, match=r"build-manifest\.json does not match release"):
        inspect_archive(runtime)


def test_source_inspection_requires_the_selected_rebuild_material(source: Path) -> None:
    files, modes = read_zip(source)
    files.pop("SHA256SUMS")
    files.pop("BUILD-LINUX.txt")
    write_zip(source, files, {name for name, mode in modes.items() if mode & 0o111})
    with pytest.raises(SystemExit, match=r"lack required build material: BUILD-LINUX\.txt"):
        inspect_archive(source)


def test_source_inspection_rejects_changed_project_bytes_with_consistent_zip_checksums(
    source: Path,
) -> None:
    files, modes = read_zip(source)
    files.pop("SHA256SUMS")
    files["project/common/example.c"] = b"changed corresponding source\n"
    write_zip(source, files, {name for name, mode in modes.items() if mode & 0o111})
    with pytest.raises(SystemExit, match="sources differ from their release identity"):
        inspect_archive(source)


def test_source_inspection_rejects_version_different_from_the_source_declaration(
    source: Path,
) -> None:
    files, modes = read_zip(source)
    files.pop("SHA256SUMS")
    for name in ("DISTRIBUTION.json", "project/.fplinux-release.json"):
        metadata = json.loads(files[name])
        metadata["release_version"] = "1.0.1"
        files[name] = json_bytes(metadata)
    write_zip(source, files, {name for name, mode in modes.items() if mode & 0o111})

    with pytest.raises(SystemExit, match="sources differ from their release identity"):
        inspect_archive(source)


def test_release_inspection_rejects_changed_dependency_part(copied_distribution: Path) -> None:
    next(copied_distribution.glob("*.part-00000")).write_bytes(b"changed original\n")
    with pytest.raises(SystemExit, match="part is missing or mismatched"):
        inspect_distribution(copied_distribution)
