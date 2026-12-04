# SPDX-License-Identifier: GPL-2.0-only
"""Select package ownership and the transitive local aport graph."""

from __future__ import annotations

from collections.abc import Mapping
from graphlib import TopologicalSorter
from typing import TYPE_CHECKING

from fplinux_cli.common import ROOT, fail
from fplinux_cli.manifests.values import package_array

from . import registration
from .lock import _package_id
from .sources import aport_project_sources, aport_runtime_dependencies

if TYPE_CHECKING:
    from collections.abc import Sequence
    from pathlib import Path


def service_ram_packages(root: Path = ROOT) -> tuple[str, ...]:
    """Select the reader, transport and offline card-writer userspace."""
    return _canonical_packages(
        (
            "fplinux-apk-tools",
            "fplinux-base",
            "fplinux-busybox",
            "fplinux-dropbear",
            "fplinux-libdrm",
            "fplinux-openrc",
            "fplinux-session-preparation",
            "fplinux-ssh",
            "fplinux-uclient",
            "fplinux-usb-gadget",
        ),
        root,
    )


def _declared_packages(config: Mapping[str, object], owner: str, layer: str) -> tuple[str, ...]:
    table = config.get(layer)
    optional = (
        {"card_packages", "shared_ram", "bluetooth_firmware_group"}
        if owner == "platform" and layer == "rootfs"
        else set()
    )
    if (
        not isinstance(table, Mapping)
        or "packages" not in table
        or set(table) - {"packages"} - optional
    ):
        fail(f"{owner} {layer} has invalid package fields")
    raw = table.get("packages")
    if not isinstance(raw, list):
        fail(f"{owner} {layer} packages must be an array")
    result = tuple(
        _package_id(package, f"{owner} {layer} packages[{index}]")
        for index, package in enumerate(raw)
    )
    if len(set(result)) != len(result):
        fail(f"{owner} {layer} packages must not contain duplicates")
    return result


def _target_rootfs(
    config: Mapping[str, object],
) -> tuple[tuple[str, ...], tuple[str, ...]]:
    """Read normalized target base packages and its optional profile delta."""
    table = config.get("rootfs")
    package_fields = {
        "base_packages",
        "packages",
    }
    if not isinstance(table, Mapping) or set(table) != package_fields:
        fail("normalized target rootfs must contain exactly base_packages and packages")

    def read(field: str) -> tuple[str, ...]:
        raw = table.get(field)
        if not isinstance(raw, list):
            fail(f"normalized target rootfs {field} must be an array")
        result = tuple(
            _package_id(package, f"normalized target rootfs {field}[{index}]")
            for index, package in enumerate(raw)
        )
        if len(set(result)) != len(result):
            fail(f"normalized target rootfs {field} must not contain duplicates")
        return result

    return read("base_packages"), read("packages")


def _canonical_packages(packages: Sequence[str], root: Path) -> tuple[str, ...]:
    result = tuple(sorted(_package_id(package, "FPLinux package") for package in packages))
    if len(set(result)) != len(result):
        fail("FPLinux package set must not contain duplicates")
    for package in result:
        aport = root / "alpine/aports" / registration.aport_producer(package)
        if aport.is_symlink() or not aport.is_dir():
            fail(f"selected aport is missing or invalid: {package}")
        apkbuild = aport / "APKBUILD"
        if apkbuild.is_symlink() or not apkbuild.is_file():
            fail(f"selected aport has no regular APKBUILD: {package}")
    return result


def _radio_rootfs_packages(
    platform: Mapping[str, object], target: Mapping[str, object], profile_packages: Sequence[str]
) -> tuple[str, ...]:
    data = target.get("device_data")
    groups = data.get("groups") if isinstance(data, Mapping) else None
    groups = groups if isinstance(groups, Mapping) else {}
    rootfs = platform.get("rootfs")
    firmware_group = (
        rootfs.get("bluetooth_firmware_group") if isinstance(rootfs, Mapping) else None
    )
    # A shared system-card root has no board data but may preinstall BlueALSA.
    has_bluetooth = (
        "bluetooth" in groups
        or (isinstance(firmware_group, str) and firmware_group in groups)
        or "fplinux-bluealsa" in profile_packages
    )
    bluetooth = (
        ("fplinux-bluetooth", "fplinux-bluez", "fplinux-bluez-glib") if has_bluetooth else ()
    )
    fm = ("fplinux-fm",) if "fm-radio" in groups else ()
    return (*bluetooth, *fm)


def selected_base_packages(
    platform_config: Mapping[str, object],
    target_config: Mapping[str, object],
    root: Path = ROOT,
) -> tuple[str, ...]:
    """Resolve the mandatory common, platform, target and profile packages."""
    base_packages, profile_packages = _target_rootfs(target_config)
    owners: dict[str, str] = {}
    for owner, packages in (
        ("common", registration.COMMON_PACKAGES),
        (
            "build type",
            ("fplinux-debug-tools",) if target_config.get("build_type") == "debug" else (),
        ),
        ("platform", _declared_packages(platform_config, "platform", "rootfs")),
        ("radio", _radio_rootfs_packages(platform_config, target_config, profile_packages)),
    ):
        for package in packages:
            previous = owners.get(package)
            if previous is not None:
                fail(f"package {package} is owned by both {previous} and {owner}")
            owners[package] = owner
    duplicate_additions = set(base_packages) & set(owners)
    if duplicate_additions:
        fail(
            "target rootfs base_packages duplicate inherited package ownership: "
            + ", ".join(sorted(duplicate_additions))
        )
    for package in base_packages:
        owners[package] = "target"
    duplicate_additions = set(profile_packages) & set(owners)
    if duplicate_additions:
        fail(
            "target profile rootfs packages duplicate base ownership: "
            + ", ".join(sorted(duplicate_additions))
        )
    for package in profile_packages:
        owners[package] = "profile"
    font_sizes = {"fplinux-font-terminus-6x12", "fplinux-font-terminus-8x16"}
    selected_fonts = set(owners) & font_sizes
    if len(selected_fonts) > 1:
        fail("rootfs text applications require at most one Terminus font size")
    return _canonical_packages(tuple(owners), root)


def selected_applications(
    target_config: Mapping[str, object], root: Path = ROOT
) -> tuple[str, ...]:
    """Resolve the selected profile's initial application world entries."""
    applications = package_array(target_config.get("applications", []), "profile applications")
    return _canonical_packages(applications, root)


def selected_packages(
    platform_config: Mapping[str, object],
    target_config: Mapping[str, object],
    root: Path = ROOT,
) -> tuple[str, ...]:
    """Resolve all mandatory and initial application world entries."""
    base = selected_base_packages(platform_config, target_config, root)
    applications = selected_applications(target_config, root)
    overlap = set(base) & set(applications)
    if overlap:
        fail("applications duplicate mandatory rootfs packages: " + ", ".join(sorted(overlap)))
    return tuple(sorted((*base, *applications)))


def local_runtime_closure(packages: Sequence[str], root: Path = ROOT) -> set[str]:
    """Follow main-package runtime dependencies backed by current local aports."""
    resolved = set(packages)
    pending = list(packages)
    while pending:
        package = pending.pop()
        if registration.aport_producer(package) != package:
            continue
        for name in aport_runtime_dependencies(root, package):
            if name in resolved:
                continue
            aport = root / "alpine/aports" / registration.aport_producer(name) / "APKBUILD"
            if aport.is_file():
                resolved.add(name)
                pending.append(name)
    return resolved


def bundle_packages(
    platform_config: Mapping[str, object],
    target_config: Mapping[str, object],
    rootfs_packages: Sequence[str],
    root: Path = ROOT,
) -> tuple[str, ...]:
    """Resolve application and optional APKs with their local dependencies outside the base."""
    bluetooth_audio = (
        ("fplinux-bluealsa",)
        if "fplinux-bluetooth" in rootfs_packages and "fplinux-bluealsa" not in rootfs_packages
        else ()
    )
    owners: dict[str, str] = {}
    for owner, packages in (
        ("platform", _declared_packages(platform_config, "platform", "bundle")),
        ("target", _declared_packages(target_config, "target", "bundle")),
        ("Bluetooth audio", bluetooth_audio),
    ):
        for package in packages:
            previous = owners.get(package)
            if previous is not None:
                fail(f"bundle package {package} is owned by both {previous} and {owner}")
            owners[package] = owner
    profile_packages = (
        set(_target_rootfs(target_config)[1]) if "rootfs" in target_config else set()
    )
    for package in profile_packages & set(rootfs_packages):
        if owners.get(package) == "platform":
            del owners[package]
    applications = set(selected_applications(target_config, root))
    result = _canonical_packages(tuple(owners.keys() | applications), root)
    base_packages = set(rootfs_packages) - applications
    rootfs = local_runtime_closure(tuple(base_packages), root)
    overlap = set(result) & rootfs
    if overlap:
        fail(
            "packages cannot be both rootfs-selected and bundle-published: "
            + ", ".join(sorted(overlap))
        )
    return _canonical_packages(tuple(local_runtime_closure(result, root) - rootfs), root)


def shared_aport_sources(
    package: str, root: Path = ROOT, *, template: str | None = None
) -> tuple[Path, ...]:
    """Return canonical project sources copied into one consuming aport."""
    name = _package_id(package, "FPLinux package")
    sources = (
        *registration.SHARED_APORT_SOURCES.get(name, ()),
        *aport_project_sources(root, name, template=template),
    )
    return tuple(root / relative for relative in sources)


def _aport_dependency_graph(packages: Sequence[str]) -> dict[str, tuple[str, ...]]:
    graph: dict[str, tuple[str, ...]] = {}
    pending = sorted({registration.aport_producer(package) for package in packages})
    while pending:
        producer = pending.pop()
        if producer in graph:
            continue
        dependencies = tuple(
            sorted(
                {
                    registration.aport_producer(
                        dependency.package
                        if isinstance(dependency, registration.AvailableAport)
                        else dependency
                    )
                    for dependency in registration.LOCAL_BUILD_DEPENDENCIES.get(producer, ())
                }
            )
        )
        graph[producer] = dependencies
        pending.extend(dependencies)
    return {producer: graph[producer] for producer in sorted(graph)}


def selected_aport_graph(packages: Sequence[str]) -> dict[str, dict[str, list[str]]]:
    """Describe the normalized declarations used by the selected producers."""
    graph = _aport_dependency_graph(packages)
    return {
        producer: {
            "dependencies": list(dependencies),
            "requested_apks": sorted(
                {
                    dependency
                    for dependency in registration.LOCAL_BUILD_DEPENDENCIES.get(producer, ())
                    if isinstance(dependency, str)
                }
            ),
            "shared_sources": sorted(set(registration.SHARED_APORT_SOURCES.get(producer, ()))),
        }
        for producer, dependencies in graph.items()
    }


def local_build_dependencies(packages: Sequence[str]) -> tuple[str, ...]:
    """Select exact local APK names directly requested in the build sysroot."""
    graph = _aport_dependency_graph(packages)
    return tuple(
        sorted(
            {
                dependency
                for producer in graph
                for dependency in registration.LOCAL_BUILD_DEPENDENCIES.get(producer, ())
                if isinstance(dependency, str)
            }
        )
    )


def aport_build_order(packages: Sequence[str]) -> tuple[str, ...]:
    """Build each producer once, after all of its declared local dependencies."""
    return tuple(TopologicalSorter(_aport_dependency_graph(packages)).static_order())
