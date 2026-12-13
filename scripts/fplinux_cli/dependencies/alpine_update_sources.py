# SPDX-License-Identifier: GPL-2.0-only
"""Project Alpine updates into coupled source and license declarations."""

from __future__ import annotations

import hashlib
import io
import re
import tarfile
from typing import TYPE_CHECKING
from urllib.parse import urlsplit

import tomlkit

if TYPE_CHECKING:
    from collections.abc import Callable, Mapping, MutableMapping
    from pathlib import Path

    from fplinux_cli.dependencies.alpine_update_locks import ApkReplacement


def _version(value: str) -> str:
    match = re.fullmatch(r"(.+)-r[0-9]+", value)
    if not match:
        raise ValueError(f"invalid Alpine package version: {value}")
    return match.group(1)


def _old_version(url: str) -> str:
    name = urlsplit(url).path.rsplit("/", 1)[-1]
    parts = name.removesuffix(".apk").rsplit("-", 2)
    if not name.endswith(".apk") or len(parts) != 3 or not re.fullmatch(r"r[0-9]+", parts[2]):
        raise ValueError(f"cannot identify Alpine package version: {url}")
    return f"{parts[1]}-{parts[2]}"


def _read(root: Path, files: Mapping[str, bytes], name: str) -> bytes:
    return files[name] if name in files else (root / name).read_bytes()


def _members(data: bytes, names: list[str], url: str) -> dict[str, bytes]:
    try:
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:*") as archive:
            result = {}
            for name in names:
                matches = [member for member in archive.getmembers() if member.name == name]
                if len(matches) != 1 or not matches[0].isfile():
                    raise ValueError(f"{url}: expected one regular archive member {name}")
                stream = archive.extractfile(matches[0])
                if stream is None:
                    raise ValueError(f"{url}: cannot read archive member {name}")
                result[name] = stream.read()
            return result
    except tarfile.TarError as error:
        raise ValueError(f"{url}: invalid source archive: {error}") from error


def _recipe(package: str, version: str) -> tuple[str, str, list[str]]:
    if not re.fullmatch(r"[0-9]+(?:\.[0-9]+)*", version):
        raise ValueError(f"{package}: unsupported upstream version {version}")
    if package == "expat":
        name = f"expat-{version}.tar.xz"
        tag = version.replace(".", "_")
        url = f"https://github.com/libexpat/libexpat/releases/download/R_{tag}/{name}"
        return name, url, [f"expat-{version}/COPYING"]
    if package == "libffi":
        name = f"libffi-{version}.tar.gz"
        return (
            name,
            f"https://github.com/libffi/libffi/releases/download/v{version}/{name}",
            [f"libffi-{version}/LICENSE"],
        )
    if package == "openssl":
        name = f"openssl-{version}.tar.gz"
        return (
            name,
            f"https://github.com/openssl/openssl/releases/download/openssl-{version}/{name}",
            [f"openssl-{version}/LICENSE.txt"],
        )
    if package == "xz":
        name = f"xz-{version}.tar.gz"
        return (
            name,
            f"https://github.com/tukaani-project/xz/archive/refs/tags/v{version}/{name}",
            [
                f"xz-{version}/COPYING",
                f"xz-{version}/COPYING.0BSD",
                f"xz-{version}/COPYING.GPLv2",
                f"xz-{version}/COPYING.GPLv3",
                f"xz-{version}/COPYING.LGPLv2.1",
            ],
        )
    if package == "zstd":
        name = f"zstd-{version}.tar.gz"
        return (
            name,
            f"https://github.com/facebook/zstd/archive/v{version}.tar.gz",
            [f"zstd-{version}/LICENSE", f"zstd-{version}/COPYING"],
        )
    raise ValueError(f"{package}: no known source recipe")


def _set_source(
    record: MutableMapping[str, object], version: str, name: str, url: str, data: bytes
) -> None:
    algorithm = record["algorithm"]
    if algorithm not in ("sha256", "sha512"):
        raise ValueError(f"{name}: unsupported source checksum algorithm {algorithm}")
    record["version"] = version
    record["name"] = name
    record["url"] = url
    record["checksum"] = hashlib.new(str(algorithm), data).hexdigest()
    if "bytes" in record:
        record["bytes"] = len(data)


def project_coupled_updates(
    root: Path,
    replacements: Mapping[str, ApkReplacement],
    origins: Mapping[str, str],
    files: Mapping[str, bytes],
    *,
    fetch: Callable[[str], bytes],
) -> dict[str, bytes]:
    """Return projected declarations without changing the checkout or inputs."""
    result = dict(files)
    source_name = "sources.lock.toml"
    host_name = "linux-host.lock.toml"
    sources = tomlkit.parse(_read(root, files, source_name).decode())
    host = tomlkit.parse(_read(root, files, host_name).decode())
    source_changed = False
    host_changed = False
    host_updates: dict[str, tuple[str, str]] = {}
    arm_ffi: tuple[str, str] | None = None
    phoneme_selected = False

    for old_url, replacement in replacements.items():
        origin = origins[old_url]
        old = _old_version(old_url)
        new = replacement.version
        old_upstream, new_upstream = _version(old), _version(new)
        arch = urlsplit(old_url).path.split("/")[-2]
        apk_name = urlsplit(old_url).path.rsplit("/", 1)[-1]

        if origin == "openjdk8" and arch == "x86_64":
            original_sources = tomlkit.parse((root / source_name).read_text())
            phoneme_selected |= any(
                original_sources[source_id]["url"] == old_url
                for source_id in ("phoneme_jdk", "phoneme_jre", "phoneme_jre_classes")
            )

        if arch == "armv7" and apk_name.startswith("libexpat-"):
            raise ValueError(
                f"expat {old} -> {new}: update fplinux-expat-dev source ID, "
                "exact dependency and notice together"
            )
        if arch == "armv7" and origin == "libffi" and old_upstream != new_upstream:
            if arm_ffi is not None and arm_ffi != (old_upstream, new_upstream):
                msg = "libffi: conflicting ARM upstream versions"
                raise ValueError(msg)
            arm_ffi = (old_upstream, new_upstream)

        if arch == "armv7" and origin == "libnl3":
            msg = (
                "libnl3: aport_libnl3_armv7_apk is coupled to APKBUILD, patch "
                "and fixed shared-library ABI; update manually"
            )
            raise ValueError(msg)

        if (
            arch == "armv7"
            and origin in {"libidn2", "libunistring"}
            and apk_name.startswith(f"{origin}-static-")
            and old_upstream != new_upstream
        ):
            raise ValueError(
                f"{origin}: {old} -> {new} requires updating the corresponding "
                "fplinux-libidn2 source archive, recipe and licenses manually"
            )

        if arch != "x86_64" or origin not in host or "version" not in host[origin]:
            continue
        previous = host_updates.get(origin)
        if previous is not None and previous != (old, new):
            raise ValueError(f"{origin}: conflicting x86_64 package versions")
        host_updates[origin] = (old, new)

    if phoneme_selected:
        source_ids = ("phoneme_jdk", "phoneme_jre", "phoneme_jre_classes")
        versions = {str(sources[source_id]["version"]) for source_id in source_ids}
        if len(versions) != 1:
            raise ValueError(
                f"openjdk8: {', '.join(source_ids)} must have the same version for "
                "fplinux-phoneme; update all three together"
            )

    for package, (old, new) in host_updates.items():
        record = host[package]
        if record["version"] != old:
            raise ValueError(
                f"{package}: linux-host version {record['version']} does not match {old}"
            )
        old_upstream, new_upstream = _version(old), _version(new)
        source_id = record["source"]
        source = sources[source_id]
        if source["version"] != old_upstream:
            raise ValueError(f"{package}: source {source_id} does not match {old}")
        if old_upstream != new_upstream:
            old_name, old_url, old_licenses = _recipe(package, old_upstream)
            if (
                source["name"] != old_name
                or source["url"] != old_url
                or list(record["licenses"]) != old_licenses
            ):
                raise ValueError(
                    f"{package}: unrecognized source or license pattern in {source_id}"
                )
            name, url, licenses = _recipe(package, new_upstream)
            data = fetch(url)
            _members(data, licenses, url)
            _set_source(source, new_upstream, name, url, data)
            record["licenses"] = licenses
            source_changed = True
        record["version"] = new
        host_changed = True

    if arm_ffi is not None:
        source = sources["aport_libffi_license"]
        old_upstream, new_upstream = arm_ffi
        expected_url = f"https://raw.githubusercontent.com/libffi/libffi/v{old_upstream}/LICENSE"
        if (
            source["version"] != old_upstream
            or source["name"] != "libffi-LICENSE"
            or source["url"] != expected_url
        ):
            msg = "libffi: unrecognized aport_libffi_license source"
            raise ValueError(msg)
        name, archive_url, licenses = _recipe("libffi", new_upstream)
        archive_license = _members(fetch(archive_url), licenses, archive_url)[licenses[0]]
        license_url = f"https://raw.githubusercontent.com/libffi/libffi/v{new_upstream}/LICENSE"
        license_data = fetch(license_url)
        if license_data != archive_license:
            raise ValueError(f"libffi: {license_url} differs from {name} LICENSE")
        _set_source(source, new_upstream, "libffi-LICENSE", license_url, license_data)
        source_changed = True

    if source_changed:
        result[source_name] = tomlkit.dumps(sources).encode()
    if host_changed:
        result[host_name] = tomlkit.dumps(host).encode()
    return result
