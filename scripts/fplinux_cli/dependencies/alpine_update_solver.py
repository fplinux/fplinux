# SPDX-License-Identifier: GPL-2.0-only
"""Select and validate replacements for unavailable locked Alpine APKs."""

from __future__ import annotations

import hashlib
import sys
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from typing import TYPE_CHECKING

from fplinux_cli.alpine.lock import load_alpine_lock
from fplinux_cli.common import sha256_file
from fplinux_cli.dependencies.alpine_update_apk import apk_sandbox
from fplinux_cli.dependencies.alpine_update_inventory import acquire_exact_apk, locked_apks
from fplinux_cli.dependencies.alpine_update_locks import ApkReplacement
from fplinux_cli.environment.definition import load_environment_lock

if TYPE_CHECKING:
    from collections.abc import Mapping
    from pathlib import Path

    from fplinux_cli.dependencies.alpine_update_apk import ApkSandbox
    from fplinux_cli.dependencies.alpine_update_inventory import LockedApk
    from fplinux_cli.reporting.run import RunReporter, Stage


@dataclass(frozen=True)
class _IndexEntry:
    version: str
    origin: str


@dataclass(frozen=True)
class _Candidate:
    entry: _IndexEntry
    path: Path


@dataclass(frozen=True)
class _Group:
    label: str
    arch: str
    urls: tuple[str, ...]
    base: bool


def _index_entries(data: bytes, names: set[str]) -> dict[str, _IndexEntry]:
    entries = {}
    for record in data.split(b"\n\n"):
        fields = {
            line[:1]: line[2:].decode("ascii")
            for line in record.splitlines()
            if line.startswith((b"P:", b"V:", b"o:"))
        }
        name = fields.get(b"P")
        if name is None or name not in names:
            continue
        version = fields.get(b"V")
        if version is None or name in entries:
            raise ValueError(f"ambiguous or missing version in Alpine index: {name}")
        entries[name] = _IndexEntry(version, fields.get(b"o", name))
    return entries


def _acquire_exact(
    packages: Mapping[str, LockedApk], cache: Path, workspace: Path, stage: Stage
) -> dict[str, Path | None]:
    def acquire(package: LockedApk) -> Path | None:
        name = hashlib.sha256(package.url.encode()).hexdigest() + ".apk"
        return acquire_exact_apk(package, cache, workspace / "exact-apks" / name)

    paths = {}
    total = len(packages)
    with ThreadPoolExecutor(max_workers=6) as workers:
        transfers = workers.map(acquire, packages.values(), buffersize=6)
        for position, (url, path) in enumerate(zip(packages, transfers, strict=True), 1):
            paths[url] = path
            state = "verified" if path is not None else "unavailable"
            stage.write(f"Exact APK {position}/{total}: {state}: {url}\n".encode())
            if position % 50 == 0 or position == total:
                print(f"dependencies: checked {position}/{total} exact APKs", file=sys.stderr)
    return paths


def _declared_groups(root: Path) -> list[_Group]:
    alpine = load_alpine_lock(root)
    arm = alpine["arch"]
    urls = {
        item["file"]: f"{alpine['repositories'][item['repository']]}/{item['file']}"
        for item in alpine["package"]
    }

    def arm_group(label: str, names: list[str], *, base: bool) -> _Group:
        return _Group(label, arm, tuple(urls[name] for name in dict.fromkeys(names)), base)

    runtime = alpine["runtime"]["packages"]
    groups = [
        arm_group("Alpine runtime", runtime, base=True),
        arm_group("Alpine sysroot", alpine["sysroot"]["packages"], base=False),
    ]
    groups.extend(
        arm_group(f"Alpine runtime with {name}", [*runtime, *additions], base=True)
        for name, additions in alpine["runtime"]["additions"].items()
    )
    environment = load_environment_lock(root)
    host = environment["base"]["arch"]
    records = {record["key"]: record for record in environment["input"]}
    bootstrap = tuple(records[key]["url"] for key in environment["selection"]["bootstrap_apks"])
    final = tuple(
        record["url"] for record in records.values() if record["purpose"] == "environment-package"
    )
    groups.extend(
        (
            _Group("LLVM bootstrap", host, bootstrap, base=True),
            _Group("build environment", host, final, base=True),
        )
    )
    return groups


def _read_candidates(
    apk: ApkSandbox, packages: Mapping[str, LockedApk], arches: set[str]
) -> dict[str, _IndexEntry]:
    repositories: dict[tuple[str, str, str], dict[str, str]] = {}
    for url, package in packages.items():
        if package.arch in arches:
            repository = (package.branch, package.arch, package.repository)
            repositories.setdefault(repository, {})[url] = package.name
    indexed = {}
    for repository, names in sorted(repositories.items()):
        entries = _index_entries(apk.index(*repository), set(names.values()))
        indexed.update({url: entries[name] for url, name in names.items() if name in entries})
    return indexed


def _new_candidate(apk: ApkSandbox, package: LockedApk, entry: _IndexEntry) -> _Candidate:
    path = apk.candidate(
        package.branch, package.arch, package.repository, package.name, entry.version
    )
    return _Candidate(entry, path)


def _select(
    apk: ApkSandbox,
    packages: Mapping[str, LockedApk],
    exact: Mapping[str, Path | None],
    groups: list[_Group],
) -> dict[str, _Candidate]:
    missing = {url for url, path in exact.items() if path is None}
    for url in sorted(missing):
        if packages[url].arch not in {"armv7", "x86_64"}:
            raise ValueError(f"updating this Alpine architecture is not supported: {url}")
    indexed = _read_candidates(apk, packages, {packages[url].arch for url in missing})
    targets = {}
    for url in sorted(missing):
        package = packages[url]
        entry = indexed.get(url)
        if entry is None or not apk.newer(package.arch, package.version, entry.version):
            raise ValueError(f"no indexed newer APK in the same repository: {url}")
        targets[url] = _new_candidate(apk, package, entry)
    checked: dict[tuple[_Group, tuple[Path, ...]], bool] = {}

    def conflict(choices: Mapping[str, _Candidate]) -> str | None:
        for group in groups:
            if not any(url in choices for url in group.urls):
                continue
            paths = []
            for url in group.urls:
                path = choices[url].path if url in choices else exact[url]
                if path is None:
                    raise ValueError(f"no APK selected for {group.label}: {url}")
                paths.append(path)
            key = (group, tuple(paths))
            if key not in checked:
                checked[key] = apk.solves(group.arch, paths, base=group.base)
            if not checked[key]:
                return group.label
        return None

    if conflict(targets) is None:
        return targets

    # Ask apk to validate the relevant split packages together. Do not broaden
    # the update to unrelated origins when the complete closure cannot be solved.
    changed_origins = {
        (packages[url].arch, candidate.entry.origin) for url, candidate in targets.items()
    }
    peers = []
    for url, entry in sorted(indexed.items()):
        package = packages[url]
        if (
            url not in targets
            and (package.arch, entry.origin) in changed_origins
            and apk.newer(package.arch, package.version, entry.version)
        ):
            targets[url] = _new_candidate(apk, package, entry)
            peers.append(url)

    incompatible = conflict(targets)
    if incompatible is not None:
        raise ValueError(f"{incompatible}: no compatible same-branch APK set; see the apk log")
    for url in peers:
        candidate = targets.pop(url)
        if conflict(targets) is not None:
            targets[url] = candidate
    return targets


def resolve_apk_updates(
    root: Path, cache: Path, workspace: Path, reporter: RunReporter
) -> tuple[dict[str, ApkReplacement], dict[str, str]]:
    """Acquire exact old pins and resolve only missing APKs and necessary peers."""
    packages = locked_apks(root)
    with reporter.stage("alpine-exact-pins") as stage:
        exact = _acquire_exact(packages, cache, workspace, stage)
    if all(path is not None for path in exact.values()):
        return {}, {}

    with reporter.stage("alpine-apk") as stage, apk_sandbox(root, cache, workspace, stage) as apk:
        selected = _select(apk, packages, exact, _declared_groups(root))
        replacements = {}
        origins = {}
        for url, candidate in selected.items():
            version = candidate.entry.version
            base = url.rsplit("/", 1)[0]
            filename = f"{packages[url].name}-{version}.apk"
            with candidate.path.open("rb") as source:
                sha512 = hashlib.file_digest(source, "sha512").hexdigest()
            replacements[url] = ApkReplacement(
                f"{base}/{filename}",
                version,
                sha256_file(candidate.path),
                sha512,
                candidate.path.stat().st_size,
            )
            origins[url] = candidate.entry.origin
    return replacements, origins
