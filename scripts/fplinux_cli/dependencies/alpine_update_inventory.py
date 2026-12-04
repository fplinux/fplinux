# SPDX-License-Identifier: GPL-2.0-only
"""Identify and acquire the exact Alpine APKs named by the three lock files."""

from __future__ import annotations

import re
from dataclasses import dataclass, replace
from typing import TYPE_CHECKING
from urllib.error import HTTPError
from urllib.parse import urlsplit

from fplinux_cli.alpine.lock import load_alpine_lock
from fplinux_cli.common import fail, load_toml
from fplinux_cli.dependencies.inputs import DependencyInput, alpine_package_input, source_input
from fplinux_cli.environment.definition import load_environment_lock
from fplinux_cli.environment.downloads import locked_file_status, transfer_verified_file
from fplinux_cli.manifests.source_catalog import resolve_source_record

if TYPE_CHECKING:
    from pathlib import Path

_HOST = "dl-cdn.alpinelinux.org"
_APK = re.compile(
    r"(?P<name>[a-z0-9][a-z0-9+._-]*?)-"
    r"(?P<version>[0-9]+(?:\.[0-9]+)*[a-z]?"
    r"(?:_(?:alpha|beta|pre|rc|cvs|svn|git|hg|p)[0-9]*)*-r[0-9]+)\.apk\Z"
)


@dataclass(frozen=True)
class LockedApk:
    """A URL and all lock identities and cache paths which declare its bytes."""

    url: str
    name: str
    version: str
    arch: str
    repository: str
    branch: str
    inputs: tuple[DependencyInput, ...]

    @property
    def filename(self) -> str:
        """Return the repository filename, not a consumer's cache filename."""
        return self.url.rsplit("/", 1)[-1]


def _identity(item: DependencyInput, branch: str) -> LockedApk:
    parsed = urlsplit(item.url)
    parts = parsed.path.split("/")
    if (
        parsed.scheme != "https"
        or parsed.netloc != _HOST
        or parsed.query
        or parsed.fragment
        or len(parts) != 6
        or parts[1:3] != ["alpine", branch]
        or parts[3] not in {"main", "community"}
        or parts[4] not in {"armv7", "x86_64", "x86"}
    ):
        fail(f"unsupported Alpine APK URL: {item.url}")
    match = _APK.fullmatch(parts[5])
    if match is None:
        fail(f"invalid Alpine APK filename: {item.url}")
    if item.arch is not None and item.arch != parts[4]:
        fail(f"Alpine APK architecture mismatch: {item.url}")
    return LockedApk(
        item.url, match["name"], match["version"], parts[4], parts[3], branch, (item,)
    )


def locked_apks(root: Path) -> dict[str, LockedApk]:
    """Read only alpine, environment and sources locks; index exact URLs and consumers."""
    alpine = load_alpine_lock(root)
    branch = alpine["branch"]
    inputs = [alpine_package_input(alpine, record) for record in alpine["package"]]
    inputs.extend(
        DependencyInput(
            key=record["key"],
            url=record["url"],
            sha256=record.get("sha256"),
            size=record.get("bytes"),
            destination=record["destination"],
            purpose=record["purpose"],
            arch=record.get("arch"),
            checksum=record.get("checksum"),
            algorithm=record.get("algorithm", "sha256"),
        )
        for record in load_environment_lock(root)["input"]
        if record["purpose"] in {"environment-package", "environment-bootstrap-package"}
    )
    for source_id, record in load_toml(root / "sources.lock.toml").items():
        if not isinstance(record, dict) or not isinstance(record.get("url"), str):
            continue
        parsed = urlsplit(record["url"])
        if (
            parsed.netloc == _HOST
            and parsed.path.startswith(f"/alpine/{branch}/")
            and parsed.path.endswith(".apk")
        ):
            inputs.append(source_input(resolve_source_record(source_id, record)))
    result: dict[str, LockedApk] = {}
    for item in inputs:
        package = _identity(item, branch)
        previous = result.get(item.url)
        if previous is not None:
            package = replace(previous, inputs=(*previous.inputs, item))
        result[item.url] = package
    return result


def _matches(path: Path, package: LockedApk) -> bool:
    return all(
        locked_file_status(
            path, item.checksum or item.sha256 or "", algorithm=item.algorithm, size=item.size
        )
        == "present"
        for item in package.inputs
    )


def acquire_exact_apk(package: LockedApk, cache: Path, destination: Path) -> Path | None:
    """Reuse verified cached bytes or transfer privately; only HTTP 404/410 means absent.

    ``destination`` is a private file path, not a canonical package cache path; it must not
    already exist.
    Every consumer's checksum and declared size must agree with the returned bytes.
    """
    if not package.inputs:
        fail(f"Alpine APK has no locked identities: {package.url}")
    for item in package.inputs:
        if item.url != package.url:
            fail(f"Alpine APK input URL mismatch: {item.key}")
        identity = _identity(item, package.branch)
        if (identity.name, identity.version, identity.arch, identity.repository) != (
            package.name,
            package.version,
            package.arch,
            package.repository,
        ):
            fail(f"Alpine APK identity mismatch: {package.url}")
    for item in package.inputs:
        path = cache / item.destination
        if _matches(path, package):
            return path
    if any(
        destination.resolve() == (cache / item.destination).resolve() for item in package.inputs
    ):
        fail(f"Alpine APK destination must not be a canonical cache path: {destination}")
    if destination.exists() or destination.is_symlink():
        fail(f"Alpine APK destination already exists: {destination}")
    destination.parent.mkdir(parents=True, exist_ok=True)

    def verify(path: Path) -> None:
        if not _matches(path, package):
            fail(f"locked Alpine APK checksum or size mismatch: {package.url}")

    try:
        return transfer_verified_file(package.url, destination, verify=verify)
    except HTTPError as error:
        if error.code in {404, 410}:
            return None
        raise
