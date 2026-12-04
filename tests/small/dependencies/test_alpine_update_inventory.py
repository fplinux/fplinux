# SPDX-License-Identifier: GPL-2.0-only
"""Inventory and recover the precise APKs declared by the lock files."""

import hashlib
import io
import shutil
from dataclasses import replace
from email.message import Message
from pathlib import Path
from urllib.error import HTTPError, URLError

import pytest
from fplinux_cli.dependencies.alpine_update_inventory import (
    LockedApk,
    acquire_exact_apk,
    locked_apks,
)
from fplinux_cli.dependencies.inputs import DependencyInput

ROOT = Path(__file__).resolve().parents[3]
URL = "https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/libstdc++-15.2.0-r5.apk"
DATA = b"exact apk bytes"


def package() -> LockedApk:
    sha256 = DependencyInput(
        "environment:lib",
        URL,
        hashlib.sha256(DATA).hexdigest(),
        len(DATA),
        "downloads/environment/lib.apk",
        "environment-package",
        "x86_64",
    )
    sha512 = DependencyInput(
        "source:lib",
        URL,
        None,
        len(DATA),
        "downloads/sources/lib/lib.apk",
        "source-original",
        checksum=hashlib.sha512(DATA).hexdigest(),
        algorithm="sha512",
    )
    return LockedApk(URL, "libstdc++", "15.2.0-r5", "x86_64", "main", "v3.24", (sha256, sha512))


def test_inventory_works_with_only_three_lock_files(tmp_path: Path) -> None:
    for name in ("alpine.lock.toml", "environment.lock.toml", "sources.lock.toml"):
        shutil.copyfile(ROOT / name, tmp_path / name)
    packages = locked_apks(tmp_path)
    arm = packages["https://dl-cdn.alpinelinux.org/alpine/v3.24/main/armv7/libnl3-3.11.0-r0.apk"]
    assert (arm.name, arm.version, arm.arch, arm.repository) == (
        "libnl3",
        "3.11.0-r0",
        "armv7",
        "main",
    )
    assert any(item.key == "source:aport_libnl3_armv7_apk" for item in arm.inputs)
    direct = packages[
        "https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86/libstdc++-dev-15.2.0-r5.apk"
    ]
    assert (direct.name, direct.version, direct.arch) == ("libstdc++-dev", "15.2.0-r5", "x86")
    purposes = {item.purpose for apk in packages.values() for item in apk.inputs}
    assert {"environment-package", "environment-bootstrap-package"} <= purposes
    assert any(len(apk.inputs) > 1 for apk in packages.values())


def test_verified_cache_requires_all_lock_identities(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    item = package()
    cache = tmp_path / "cache"
    cached = cache / item.inputs[0].destination
    cached.parent.mkdir(parents=True)
    cached.write_bytes(DATA)

    def no_network(*_args: object, **_kwargs: object) -> None:
        message = "network used"
        raise AssertionError(message)

    monkeypatch.setattr("urllib.request.urlopen", no_network)
    assert acquire_exact_apk(item, cache, tmp_path / "private" / "lib.apk") == cached
    bad = replace(item.inputs[1], checksum="0" * 128)
    with pytest.raises(AssertionError, match="network used"):
        acquire_exact_apk(
            replace(item, inputs=(item.inputs[0], bad)), cache, tmp_path / "private" / "lib.apk"
        )


def test_download_checks_all_identities_and_does_not_replace_cache(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    item = package()
    cache = tmp_path / "cache"
    cached = cache / item.inputs[0].destination
    cached.parent.mkdir(parents=True)
    cached.write_bytes(b"bad")
    monkeypatch.setattr("urllib.request.urlopen", lambda *_args, **_kwargs: io.BytesIO(DATA))
    destination = tmp_path / "private" / "lib.apk"
    assert acquire_exact_apk(item, cache, destination) == destination
    assert destination.read_bytes() == DATA
    assert cached.read_bytes() == b"bad"
    bad = replace(item.inputs[1], checksum="0" * 128)
    with pytest.raises(SystemExit, match="mismatch"):
        acquire_exact_apk(
            replace(item, inputs=(item.inputs[0], bad)), cache, tmp_path / "private" / "bad.apk"
        )
    assert not (tmp_path / "private" / "bad.apk").exists()


def test_download_into_private_directory_within_cache(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    cache = tmp_path / "cache"
    destination = cache / ".update-private" / "lib.apk"
    monkeypatch.setattr("urllib.request.urlopen", lambda *_args, **_kwargs: io.BytesIO(DATA))
    assert acquire_exact_apk(package(), cache, destination) == destination
    assert destination.read_bytes() == DATA
    assert not (cache / package().inputs[0].destination).exists()


def test_canonical_cache_destination_is_not_overwritten(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    item = package()
    cache = tmp_path / "cache"
    destination = cache / item.inputs[0].destination
    monkeypatch.setattr("urllib.request.urlopen", lambda *_args, **_kwargs: io.BytesIO(DATA))
    with pytest.raises(SystemExit, match="canonical cache path"):
        acquire_exact_apk(item, cache, destination)
    assert not destination.exists()


@pytest.mark.parametrize("status", [404, 410, 403, 500])
def test_only_missing_http_statuses_are_absent(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, status: int
) -> None:
    def error(*_args: object, **_kwargs: object) -> None:
        raise HTTPError(URL, status, "failure", Message(), None)

    monkeypatch.setattr("urllib.request.urlopen", error)
    destination = tmp_path / "private" / "lib.apk"
    if status in {404, 410}:
        assert acquire_exact_apk(package(), tmp_path / "cache", destination) is None
    else:
        with pytest.raises(HTTPError) as caught:
            acquire_exact_apk(package(), tmp_path / "cache", destination)
        assert caught.value.code == status
    assert not destination.exists()


def test_network_error_and_out_of_scope_url_are_not_absence(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    def error(*_args: object, **_kwargs: object) -> None:
        message = "failure"
        raise URLError(message)

    monkeypatch.setattr("urllib.request.urlopen", error)
    with pytest.raises(URLError):
        acquire_exact_apk(package(), tmp_path / "cache", tmp_path / "private" / "lib.apk")
    item = package()
    url = URL.replace("dl-cdn.alpinelinux.org", "example.org")
    with pytest.raises(SystemExit, match="unsupported Alpine APK URL"):
        acquire_exact_apk(
            replace(item, url=url, inputs=tuple(replace(i, url=url) for i in item.inputs)),
            tmp_path / "cache",
            tmp_path / "private" / "other.apk",
        )
