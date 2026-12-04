# SPDX-License-Identifier: GPL-2.0-only
"""Project resolved APK replacements into the existing lock documents."""

from __future__ import annotations

import re
from dataclasses import dataclass
from typing import TYPE_CHECKING
from urllib.parse import urlsplit

import tomlkit

if TYPE_CHECKING:
    from collections.abc import Mapping, MutableSequence
    from pathlib import Path


@dataclass(frozen=True)
class ApkReplacement:
    """Verified metadata for a replacement APK."""

    url: str
    version: str
    sha256: str
    sha512: str
    size: int


class ApkProjectionError(ValueError):
    """A replacement cannot be represented safely in the existing locks."""


_APK = re.compile(
    r"(?P<name>[a-z0-9][a-z0-9+_.-]*)-(?P<version>[0-9][A-Za-z0-9._+~]*-r[0-9]+)\.apk\Z"
)
_HEX = re.compile(r"[0-9a-f]+\Z")


def _apk_url(url: str) -> tuple[str, str, str, str]:
    parsed = urlsplit(url)
    parts = parsed.path.split("/")
    match = _APK.fullmatch(parts[-1])
    if (
        parsed.scheme != "https"
        or parsed.netloc != "dl-cdn.alpinelinux.org"
        or parsed.query
        or parsed.fragment
        or len(parts) != 6
        or parts[1] != "alpine"
        or not re.fullmatch(r"v[0-9]+\.[0-9]+", parts[2])
        or parts[3] not in {"main", "community"}
        or parts[4] not in {"armv7", "x86_64", "x86"}
        or match is None
    ):
        raise ApkProjectionError(f"invalid APK URL: {url}")
    return match["name"], match["version"], parts[-1], "/".join(parts[:-1])


def _validate(old_url: str, replacement: ApkReplacement) -> tuple[str, str, str, str]:
    name, old_version, old_file, base = _apk_url(old_url)
    new_name, version, new_file, new_base = _apk_url(replacement.url)
    if new_name != name or base != new_base or version != replacement.version:
        raise ApkProjectionError(f"APK identity mismatch: {old_url}")
    if (
        len(replacement.sha256) != 64
        or len(replacement.sha512) != 128
        or not _HEX.fullmatch(replacement.sha256)
        or not _HEX.fullmatch(replacement.sha512)
        or type(replacement.size) is not int
        or replacement.size <= 0
    ):
        raise ApkProjectionError(f"invalid APK metadata: {old_url}")
    return name, old_version, old_file, new_file


def _replace_array_values(array: MutableSequence[str], old: str, new: str) -> int:
    count = 0
    for index, value in enumerate(array):
        if value == old:
            array[index] = new
            count += 1
    return count


def project_apk_replacements(
    root: Path, replacements: Mapping[str, ApkReplacement]
) -> dict[str, bytes]:
    """Return changed lock bytes without writing to the checkout."""
    if not replacements:
        return {}
    details = {old: _validate(old, replacement) for old, replacement in replacements.items()}
    if len({replacement.url for replacement in replacements.values()}) != len(replacements):
        message = "multiple APK replacements have the same destination"
        raise ApkProjectionError(message)
    if any(
        replacement.url in replacements and replacement.url != old
        for old, replacement in replacements.items()
    ):
        message = "overlapping APK replacements"
        raise ApkProjectionError(message)

    originals = {}
    documents = {}
    for filename in ("alpine.lock.toml", "environment.lock.toml", "sources.lock.toml"):
        try:
            originals[filename] = (root / filename).read_bytes()
            documents[filename] = tomlkit.parse(originals[filename].decode("utf-8"))
        except (OSError, UnicodeError, ValueError) as error:
            raise ApkProjectionError(f"cannot read {filename}: {error}") from error

    alpine = documents["alpine.lock.toml"]
    environment = documents["environment.lock.toml"]
    sources = documents["sources.lock.toml"]
    found = dict.fromkeys(replacements, 0)
    catalogue_changed = False
    try:
        for old_url, replacement in replacements.items():
            name, old_version, old_file, new_file = details[old_url]
            old_base = old_url.rsplit("/", 1)[0]

            matches = [
                package
                for package in alpine["package"]
                if f"{alpine['repositories'][package['repository']]}/{package['file']}" == old_url
            ]
            if len(matches) > 1:
                raise ApkProjectionError(f"duplicate Alpine package: {old_url}")
            if (
                not matches
                and alpine["arch"] == old_base.rsplit("/", 1)[1]
                and any(package["file"] == old_file for package in alpine["package"])
            ):
                raise ApkProjectionError(f"inconsistent Alpine repository: {old_url}")
            if matches:
                package = matches[0]
                package["file"] = new_file
                package["sha256"] = replacement.sha256
                package["bytes"] = replacement.size
                catalogue_changed = True
                found[old_url] += 1
                _replace_array_values(alpine["runtime"]["packages"], old_file, new_file)
                for array in alpine["runtime"]["additions"].values():
                    _replace_array_values(array, old_file, new_file)
                _replace_array_values(alpine["sysroot"]["packages"], old_file, new_file)

            inputs = [item for item in environment["input"] if item.get("url") == old_url]
            if len(inputs) > 1:
                raise ApkProjectionError(f"duplicate environment input: {old_url}")
            arch = old_base.rsplit("/", 1)[1]
            old_key = f"environment:apk:{arch}:{old_file}"
            if environment["selection"]["arch"] == arch:
                bootstrap = environment["selection"]["bootstrap_apks"]
                if old_key in bootstrap and not inputs:
                    raise ApkProjectionError(f"missing environment input: {old_url}")
                for group in environment["selection"]["apk_groups"]:
                    found[old_url] += _replace_array_values(
                        group, f"{name}={old_version}", f"{name}={replacement.version}"
                    )
            if inputs:
                item = inputs[0]
                repo = old_base.rsplit("/", 2)[1]
                new_key = f"environment:apk:{arch}:{new_file}"
                old_destination = f"downloads/environment/apk/{repo}/{arch}/{old_file}"
                if (
                    item["key"] != old_key
                    or item["destination"] != old_destination
                    or item["arch"] != arch
                    or environment["selection"]["arch"] != arch
                ):
                    raise ApkProjectionError(f"inconsistent environment input: {old_url}")
                item["key"] = new_key
                item["url"] = replacement.url
                item["destination"] = old_destination[: -len(old_file)] + new_file
                if "sha256" in item and "checksum" not in item and "algorithm" not in item:
                    item["sha256"] = replacement.sha256
                elif (
                    "sha256" not in item
                    and item.get("algorithm") == "sha512"
                    and "checksum" in item
                ):
                    item["checksum"] = replacement.sha512
                else:
                    raise ApkProjectionError(f"invalid environment checksum owner: {old_url}")
                item["bytes"] = replacement.size
                _replace_array_values(environment["selection"]["bootstrap_apks"], old_key, new_key)
                found[old_url] += 1

            source_matches = [
                source
                for source in sources.values()
                if hasattr(source, "get") and source.get("url") == old_url
            ]
            for source in source_matches:
                source_name = source["name"]
                algorithm = source["algorithm"]
                if (
                    source["version"] != old_version
                    or not isinstance(source_name, str)
                    or not source_name.endswith(old_file)
                    or algorithm not in {"sha256", "sha512"}
                ):
                    raise ApkProjectionError(f"malformed APK source: {old_url}")
                source["name"] = source_name[: -len(old_file)] + new_file
                source["version"] = replacement.version
                source["url"] = replacement.url
                source["checksum"] = getattr(replacement, algorithm)
                if "bytes" in source:
                    source["bytes"] = replacement.size
                found[old_url] += 1

        unknown = [url for url, count in found.items() if not count]
        if unknown:
            raise ApkProjectionError(f"unknown APK replacement: {unknown[0]}")

        packages = alpine["package"]
        sorted_packages = sorted(packages, key=lambda package: package["file"])
        if catalogue_changed and list(packages) != sorted_packages:
            for index, package in enumerate(sorted_packages):
                packages[index] = package
    except (KeyError, TypeError, AttributeError) as error:
        raise ApkProjectionError(
            f"malformed lock or inconsistent APK reference: {error}"
        ) from error

    result = {}
    for filename, document in documents.items():
        data = tomlkit.dumps(document).encode("utf-8")
        if data != originals[filename]:
            result[filename] = data
    return result
