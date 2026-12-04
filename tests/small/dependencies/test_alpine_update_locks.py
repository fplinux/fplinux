# SPDX-License-Identifier: GPL-2.0-only
"""Tests for projecting resolved APKs into lock files."""

from __future__ import annotations

import tomllib
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.dependencies.alpine_update_locks import (
    ApkProjectionError,
    ApkReplacement,
    project_apk_replacements,
)

if TYPE_CHECKING:
    from pathlib import Path

BASE = "https://dl-cdn.alpinelinux.org/alpine/v3.24"
OLD_ARM = f"{BASE}/main/armv7/zlib-1.0-r0.apk"
OLD_HOST = f"{BASE}/community/x86_64/tool-1.0-r0.apk"


@pytest.fixture
def checkout(tmp_path: Path) -> Path:
    (tmp_path / "alpine.lock.toml").write_text(
        """arch = "armv7"
[repositories]
main = "https://dl-cdn.alpinelinux.org/alpine/v3.24/main/armv7"
[runtime]
packages = ["zlib-1.0-r0.apk"] # keep this comment
[runtime.additions]
feature = ["zlib-1.0-r0.apk"]
[sysroot]
packages = ["zlib-1.0-r0.apk"]
[[package]]
repository = "main"
file = "zlib-1.0-r0.apk"
sha256 = "old"
bytes = 1
""",
        encoding="utf-8",
    )
    (tmp_path / "environment.lock.toml").write_text(
        f"""[selection]
arch = "x86_64"
apk_groups = [["tool=1.0-r0", "other=1-r0"]]
bootstrap_apks = ["environment:apk:x86_64:tool-1.0-r0.apk"]
[[input]]
key = "environment:apk:x86_64:tool-1.0-r0.apk"
url = "{OLD_HOST}"
destination = "downloads/environment/apk/community/x86_64/tool-1.0-r0.apk"
sha256 = "old"
bytes = 2
arch = "x86_64"
purpose = "environment-package"
""",
        encoding="utf-8",
    )
    (tmp_path / "sources.lock.toml").write_text(
        f"""[source]
version = "1.0-r0"
name = "phoneME-zlib-1.0-r0.apk"
url = "{OLD_ARM}"
algorithm = "sha512"
checksum = "old"
bytes = 1
""",
        encoding="utf-8",
    )
    return tmp_path


def replacement(old: str) -> ApkReplacement:
    return ApkReplacement(old.replace("1.0-r0", "2.0-r1"), "2.0-r1", "a" * 64, "b" * 128, 42)


def test_projects_references_and_preserves_unrelated_content(checkout: Path) -> None:
    original = (checkout / "alpine.lock.toml").read_bytes()
    result = project_apk_replacements(
        checkout, {OLD_ARM: replacement(OLD_ARM), OLD_HOST: replacement(OLD_HOST)}
    )
    assert set(result) == {"alpine.lock.toml", "environment.lock.toml", "sources.lock.toml"}
    assert (checkout / "alpine.lock.toml").read_bytes() == original
    assert b"# keep this comment" in result["alpine.lock.toml"]
    alpine = tomllib.loads(result["alpine.lock.toml"].decode())
    assert alpine["runtime"]["packages"] == ["zlib-2.0-r1.apk"]
    assert alpine["runtime"]["additions"]["feature"] == ["zlib-2.0-r1.apk"]
    assert alpine["sysroot"]["packages"] == ["zlib-2.0-r1.apk"]
    assert alpine["package"][0]["sha256"] == "a" * 64
    env = tomllib.loads(result["environment.lock.toml"].decode())
    assert env["selection"]["apk_groups"] == [["tool=2.0-r1", "other=1-r0"]]
    assert env["selection"]["bootstrap_apks"] == ["environment:apk:x86_64:tool-2.0-r1.apk"]
    assert env["input"][0]["destination"].endswith("/tool-2.0-r1.apk")
    assert env["input"][0]["purpose"] == "environment-package"
    assert env["input"][0]["sha256"] == "a" * 64
    assert "checksum" not in env["input"][0]
    source = tomllib.loads(result["sources.lock.toml"].decode())["source"]
    assert source["name"] == "phoneME-zlib-2.0-r1.apk"
    assert source["checksum"] == "b" * 128
    assert source["bytes"] == 42


def test_preserves_environment_sha512_checksum_owner(checkout: Path) -> None:
    path = checkout / "environment.lock.toml"
    content = path.read_text(encoding="utf-8")
    path.write_text(
        content.replace('sha256 = "old"', 'algorithm = "sha512"\nchecksum = "old"'),
        encoding="utf-8",
    )
    result = project_apk_replacements(checkout, {OLD_HOST: replacement(OLD_HOST)})
    item = tomllib.loads(result["environment.lock.toml"].decode())["input"][0]
    assert item["algorithm"] == "sha512"
    assert item["checksum"] == "b" * 128
    assert "sha256" not in item
    assert item["purpose"] == "environment-package"


def test_rejects_multiple_environment_checksum_owners(checkout: Path) -> None:
    path = checkout / "environment.lock.toml"
    content = path.read_text(encoding="utf-8")
    path.write_text(
        content.replace(
            'sha256 = "old"', 'sha256 = "old"\nalgorithm = "sha512"\nchecksum = "old"'
        ),
        encoding="utf-8",
    )
    with pytest.raises(ApkProjectionError, match="invalid environment checksum owner"):
        project_apk_replacements(checkout, {OLD_HOST: replacement(OLD_HOST)})


@pytest.mark.parametrize("filename", ["bad%name-2.0-r1.apk", "zlib-2.0-beta-r1.apk"])
def test_rejects_invalid_apk_filename(checkout: Path, filename: str) -> None:
    invalid = ApkReplacement(f"{BASE}/main/armv7/{filename}", "2.0-r1", "a" * 64, "b" * 128, 42)
    with pytest.raises(ApkProjectionError, match="invalid APK URL"):
        project_apk_replacements(checkout, {OLD_ARM: invalid})


def test_rejects_unknown_or_changed_identity(checkout: Path) -> None:
    unknown = f"{BASE}/main/armv7/missing-1.0-r0.apk"
    with pytest.raises(ApkProjectionError, match="unknown APK replacement"):
        project_apk_replacements(checkout, {unknown: replacement(unknown)})
    invalid = ApkReplacement(
        f"{BASE}/community/armv7/zlib-2.0-r1.apk", "2.0-r1", "a" * 64, "b" * 128, 42
    )
    with pytest.raises(ApkProjectionError, match="identity mismatch"):
        project_apk_replacements(checkout, {OLD_ARM: invalid})


def test_rejects_dangling_bootstrap_reference(checkout: Path) -> None:
    path = checkout / "environment.lock.toml"
    path.write_text(path.read_text().replace(OLD_HOST, OLD_HOST.replace("tool-", "other-")))
    with pytest.raises(ApkProjectionError, match="missing environment input"):
        project_apk_replacements(checkout, {OLD_HOST: replacement(OLD_HOST)})


def test_catalogue_reorders_changed_filename_without_losing_comments(checkout: Path) -> None:
    path = checkout / "alpine.lock.toml"
    path.write_text(
        path.read_text()
        + """
[[package]] # second entry
repository = "main"
file = "zlib-1.5-r0.apk"
sha256 = "untouched"
bytes = 5
"""
    )
    result = project_apk_replacements(checkout, {OLD_ARM: replacement(OLD_ARM)})
    output = result["alpine.lock.toml"].decode()
    assert "# second entry" in output
    packages = tomllib.loads(output)["package"]
    assert [item["file"] for item in packages] == ["zlib-1.5-r0.apk", "zlib-2.0-r1.apk"]
    assert packages[0]["sha256"] == "untouched"
