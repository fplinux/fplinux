# SPDX-License-Identifier: GPL-2.0-only
"""Coupled declarations use only the selected architecture and trusted inputs."""

from __future__ import annotations

import hashlib
import io
import tarfile
import tomllib
from typing import TYPE_CHECKING

import pytest
import tomlkit
from fplinux_cli.dependencies.alpine_update_locks import ApkReplacement
from fplinux_cli.dependencies.alpine_update_sources import project_coupled_updates

from tests.cli_support import ROOT

if TYPE_CHECKING:
    from pathlib import Path

BASE = "https://dl-cdn.alpinelinux.org/alpine/v3.24/main"


@pytest.fixture
def coupled_root(tmp_path: Path) -> Path:
    (tmp_path / "sources.lock.toml").write_text(
        """
[linux_host_expat]
version = "2.10.0"
name = "expat-2.10.0.tar.xz"
url = "https://github.com/libexpat/libexpat/releases/download/R_2_10_0/expat-2.10.0.tar.xz"
algorithm = "sha256"
checksum = "old"

[aport_expat_2_10_0_tar_xz]
version = "2.10.0"
checksum = "arm-source"

[aport_libffi_license]
version = "3.5.2"
name = "libffi-LICENSE"
url = "https://raw.githubusercontent.com/libffi/libffi/v3.5.2/LICENSE"
algorithm = "sha512"
checksum = "old"

[linux_host_bzip2]
version = "1.0.8"

[linux_host_openssl]
version = "3.5.9"
name = "openssl-3.5.9.tar.gz"
url = "https://github.com/openssl/openssl/releases/download/openssl-3.5.9/openssl-3.5.9.tar.gz"
algorithm = "sha256"
checksum = "old"

[linux_host_xz]
version = "5.8.4"
name = "xz-5.8.4.tar.gz"
url = "https://github.com/tukaani-project/xz/archive/refs/tags/v5.8.4/xz-5.8.4.tar.gz"
algorithm = "sha256"
checksum = "old"

[linux_host_zstd]
version = "1.5.7"
name = "zstd-1.5.7.tar.gz"
url = "https://github.com/facebook/zstd/archive/v1.5.7.tar.gz"
algorithm = "sha256"
checksum = "old"
"""
    )
    (tmp_path / "linux-host.lock.toml").write_text(
        """
[expat]
version = "2.10.0-r0"
source = "linux_host_expat"
licenses = ["expat-2.10.0/COPYING"]

[bzip2]
version = "1.0.8-r6"
source = "linux_host_bzip2"

[openssl]
version = "3.5.9-r1"
source = "linux_host_openssl"
licenses = ["openssl-3.5.9/LICENSE.txt"]

[xz]
version = "5.8.4-r0"
source = "linux_host_xz"
licenses = [
  "xz-5.8.4/COPYING",
  "xz-5.8.4/COPYING.0BSD",
  "xz-5.8.4/COPYING.GPLv2",
  "xz-5.8.4/COPYING.GPLv3",
  "xz-5.8.4/COPYING.LGPLv2.1",
]

[zstd]
version = "1.5.7-r2"
source = "linux_host_zstd"
licenses = ["zstd-1.5.7/LICENSE", "zstd-1.5.7/COPYING"]
"""
    )
    return tmp_path


def replacement(version: str) -> ApkReplacement:
    return ApkReplacement("https://example.invalid/package.apk", version, "0" * 64, "0" * 128, 1)


def archive(members: dict[str, bytes]) -> bytes:
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w:gz") as tar:
        for name, content in members.items():
            info = tarfile.TarInfo(name)
            info.size = len(content)
            tar.addfile(info, io.BytesIO(content))
    return buffer.getvalue()


def test_x86_expat_updates_host_without_touching_arm_recipe(coupled_root: Path) -> None:
    old = f"{BASE}/x86_64/libexpat-2.10.0-r0.apk"
    content = archive({"expat-2.11.0/COPYING": b"license"})
    prior = {"other": b"keep"}
    projected = project_coupled_updates(
        coupled_root,
        {old: replacement("2.11.0-r2")},
        {old: "expat"},
        prior,
        fetch=lambda _: content,
    )
    sources = tomllib.loads(projected["sources.lock.toml"].decode())
    host = tomllib.loads(projected["linux-host.lock.toml"].decode())
    assert prior == {"other": b"keep"}
    assert projected["other"] == b"keep"
    assert host["expat"]["version"] == "2.11.0-r2"
    assert host["expat"]["licenses"] == ["expat-2.11.0/COPYING"]
    assert sources["linux_host_expat"]["checksum"] == hashlib.sha256(content).hexdigest()
    assert sources["aport_expat_2_10_0_tar_xz"] == {
        "version": "2.10.0",
        "checksum": "arm-source",
    }
    assert "alpine/aports/fplinux-expat-dev/APKBUILD" not in projected


def test_arm_libffi_license_matches_official_archive(coupled_root: Path) -> None:
    old = f"{BASE}/armv7/libffi-3.5.2-r1.apk"
    content = archive({"libffi-3.6.0/LICENSE": b"license text"})

    def fetch(url: str) -> bytes:
        return b"license text" if url.endswith("/LICENSE") else content

    projected = project_coupled_updates(
        coupled_root, {old: replacement("3.6.0-r0")}, {old: "libffi"}, {}, fetch=fetch
    )
    source = tomllib.loads(projected["sources.lock.toml"].decode())["aport_libffi_license"]
    assert source["version"] == "3.6.0"
    assert source["checksum"] == hashlib.sha512(b"license text").hexdigest()
    assert source["url"].endswith("/v3.6.0/LICENSE")
    assert "linux-host.lock.toml" not in projected


@pytest.mark.parametrize(
    ("package", "old_version", "new_version", "upstream", "name", "url", "licenses"),
    [
        (
            "openssl",
            "3.5.9-r1",
            "3.5.10-r0",
            "3.5.10",
            "openssl-3.5.10.tar.gz",
            "https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz",
            ["openssl-3.5.10/LICENSE.txt"],
        ),
        (
            "xz",
            "5.8.4-r0",
            "5.8.5-r0",
            "5.8.5",
            "xz-5.8.5.tar.gz",
            "https://github.com/tukaani-project/xz/archive/refs/tags/v5.8.5/xz-5.8.5.tar.gz",
            [
                "xz-5.8.5/COPYING",
                "xz-5.8.5/COPYING.0BSD",
                "xz-5.8.5/COPYING.GPLv2",
                "xz-5.8.5/COPYING.GPLv3",
                "xz-5.8.5/COPYING.LGPLv2.1",
            ],
        ),
    ],
)
def test_x86_host_archive_uses_recognized_upstream_pattern(  # noqa: PLR0913, PLR0917 -- archive fields stay explicit.
    coupled_root: Path,
    package: str,
    old_version: str,
    new_version: str,
    upstream: str,
    name: str,
    url: str,
    licenses: list[str],
) -> None:
    old = f"{BASE}/x86_64/{package}-{old_version}.apk"
    content = archive(dict.fromkeys(licenses, b"license"))
    projected = project_coupled_updates(
        coupled_root,
        {old: replacement(new_version)},
        {old: package},
        {},
        fetch=lambda _: content,
    )
    sources = tomllib.loads(projected["sources.lock.toml"].decode())
    host = tomllib.loads(projected["linux-host.lock.toml"].decode())
    source = sources[f"linux_host_{package}"]
    assert host[package]["version"] == new_version
    assert host[package]["licenses"] == licenses
    assert source["version"] == upstream
    assert source["name"] == name
    assert source["url"] == url
    assert source["checksum"] == hashlib.sha256(content).hexdigest()


def test_revision_only_preserves_source_and_never_fetches(coupled_root: Path) -> None:
    old = f"{BASE}/x86_64/lib2-bz2-1.0.8-r6.apk"
    projected = project_coupled_updates(
        coupled_root,
        {old: replacement("1.0.8-r7")},
        {old: "bzip2"},
        {},
        fetch=lambda url: pytest.fail(f"unexpected fetch {url}"),
    )
    assert (
        tomllib.loads(projected["linux-host.lock.toml"].decode())["bzip2"]["version"] == "1.0.8-r7"
    )
    assert "sources.lock.toml" not in projected


def test_missing_archive_license_blocks_projection(coupled_root: Path) -> None:
    old = f"{BASE}/x86_64/zstd-libs-1.5.7-r2.apk"
    with pytest.raises(ValueError, match="COPYING"):
        project_coupled_updates(
            coupled_root,
            {old: replacement("1.5.8-r0")},
            {old: "zstd"},
            {},
            fetch=lambda _: archive({"zstd-1.5.8/LICENSE": b"license"}),
        )


def test_arm_libffi_mismatched_license_blocks_projection(coupled_root: Path) -> None:
    old = f"{BASE}/armv7/libffi-3.5.2-r1.apk"
    with pytest.raises(ValueError, match="differs"):
        project_coupled_updates(
            coupled_root,
            {old: replacement("3.6.0-r0")},
            {old: "libffi"},
            {},
            fetch=lambda url: (
                b"wrong"
                if url.endswith("/LICENSE")
                else archive({"libffi-3.6.0/LICENSE": b"right"})
            ),
        )


@pytest.mark.parametrize(
    ("package", "origin"), [("libexpat-2.10.0-r0", "expat"), ("libnl3-3.11.0-r0", "libnl3")]
)
def test_unhandled_arm_couplings_fail_with_actionable_message(package: str, origin: str) -> None:
    old = f"{BASE}/armv7/{package}.apk"
    with pytest.raises(ValueError, match=origin):
        project_coupled_updates(
            ROOT, {old: replacement("9.0-r1")}, {old: origin}, {}, fetch=lambda _: b""
        )


@pytest.mark.parametrize("aligned", [False, True])
def test_phoneme_requires_aligned_projected_openjdk_versions(*, aligned: bool) -> None:
    old = (
        "https://dl-cdn.alpinelinux.org/alpine/v3.24/community/x86_64/openjdk8-jdk-8.512.01-r0.apk"
    )
    document = tomlkit.parse((ROOT / "sources.lock.toml").read_text())
    document["phoneme_jdk"]["version"] = "8.512.01-r1"
    if aligned:
        document["phoneme_jre"]["version"] = "8.512.01-r1"
        document["phoneme_jre_classes"]["version"] = "8.512.01-r1"
    files = {"sources.lock.toml": tomlkit.dumps(document).encode()}
    original = dict(files)
    args = (ROOT, {old: replacement("8.512.01-r1")}, {old: "openjdk8"}, files)
    if aligned:
        assert project_coupled_updates(*args, fetch=lambda _: b"") == files
    else:
        with pytest.raises(ValueError, match=r"phoneme_jdk.*phoneme_jre.*same version"):
            project_coupled_updates(*args, fetch=lambda _: b"")
    assert files == original


@pytest.mark.parametrize(
    ("origin", "old_version", "new_version"),
    [("libidn2", "2.3.8-r0", "2.3.9-r0"), ("libunistring", "1.4.2-r0", "1.5-r0")],
)
def test_static_upstream_change_requires_manual_source_and_license_update(
    origin: str, old_version: str, new_version: str
) -> None:
    old = f"{BASE}/armv7/{origin}-static-{old_version}.apk"
    with pytest.raises(ValueError, match=rf"{origin}.*source archive, recipe and licenses"):
        project_coupled_updates(
            ROOT, {old: replacement(new_version)}, {old: origin}, {}, fetch=lambda _: b""
        )


@pytest.mark.parametrize(
    ("origin", "old_version", "new_version"),
    [("libidn2", "2.3.8-r0", "2.3.8-r1"), ("libunistring", "1.4.2-r0", "1.4.2-r1")],
)
def test_static_revision_only_is_not_blocked(
    origin: str, old_version: str, new_version: str
) -> None:
    old = f"{BASE}/armv7/{origin}-static-{old_version}.apk"
    assert (
        project_coupled_updates(
            ROOT, {old: replacement(new_version)}, {old: origin}, {}, fetch=lambda _: b""
        )
        == {}
    )
