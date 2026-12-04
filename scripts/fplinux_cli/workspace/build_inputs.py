# SPDX-License-Identifier: GPL-2.0-only
"""Select causal target inputs and auxiliary shared-Linux sources."""

from __future__ import annotations

import tomllib
from dataclasses import dataclass
from functools import partial
from pathlib import PurePosixPath
from typing import TYPE_CHECKING, Any, Literal

from fplinux_cli.alpine.selection import (
    aport_build_order,
    bundle_packages,
    selected_aport_graph,
    selected_packages,
    shared_aport_sources,
)
from fplinux_cli.alpine.sources import aport_source_ids
from fplinux_cli.artifacts.release import current_release_context
from fplinux_cli.build.bootstrap.stage import load_boot_producer
from fplinux_cli.build.display import display_adapter_source, shared_panel_projection
from fplinux_cli.build.inputs import selected_build_sources
from fplinux_cli.build.runtime import (
    runtime_host_tools,
    runtime_needs_nand_ecc,
    runtime_source_files,
    selected_host_tool_recipes,
)
from fplinux_cli.build.sources import source_lock_entry
from fplinux_cli.common import ROOT, canonical_json_bytes, fail, sha256_bytes
from fplinux_cli.data_paths import data_root
from fplinux_cli.device_data import inputs as firmware_inputs
from fplinux_cli.environment.definition import ENVIRONMENT_RECIPE_INPUTS
from fplinux_cli.manifests.kernel import kernel_config_paths
from fplinux_cli.manifests.linux import (
    discover_linux_targets,
    is_shared_linux_operation,
    linux_declarations,
)
from fplinux_cli.manifests.paths import (
    profile_manifest_path,
    target_release_manifest_path,
)
from fplinux_cli.manifests.platform_code import platform_module_path
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.manifests.values import sha256_value
from fplinux_cli.source_paths import source_path_excluded

from .capture import (
    WorkspaceFile,
    WorkspaceSnapshot,
    read_source_file,
    snapshot_recipe,
    workspace_snapshot,
)

if TYPE_CHECKING:
    from collections.abc import Collection, Iterator, Mapping
    from pathlib import Path

    from fplinux_cli.artifacts.release_identity import ReleaseContext
    from fplinux_cli.manifests.linux import LinuxTarget

STAGED_BUILD_SOURCES = (
    *ENVIRONMENT_RECIPE_INPUTS,
    "THIRD_PARTY_NOTICES.md",
    "alpine.lock.toml",
    "sources.lock.toml",
    "alpine/abuild.conf",
    "scripts/fplinux_cli/__init__.py",
    "scripts/fplinux_cli/alpine/__init__.py",
    "scripts/fplinux_cli/alpine/selection.py",
    "scripts/fplinux_cli/alpine/lock.py",
    "scripts/fplinux_cli/alpine/recipes.py",
    "scripts/fplinux_cli/alpine/sources.py",
    "scripts/fplinux_cli/alpine/signing.py",
    "scripts/fplinux_cli/alpine/aports.py",
    "scripts/fplinux_cli/alpine/packages.py",
    "scripts/fplinux_cli/alpine/rootfs.py",
    "scripts/fplinux_cli/alpine/rootfs_state.py",
    "scripts/fplinux_cli/alpine/rootfs_verify.py",
    "scripts/fplinux_cli/alpine/rootfs_files.py",
    "scripts/fplinux_cli/artifacts/__init__.py",
    "scripts/fplinux_cli/artifacts/records.py",
    "scripts/fplinux_cli/artifacts/bundles.py",
    "scripts/fplinux_cli/artifacts/release.py",
    "scripts/fplinux_cli/artifacts/release_identity.py",
    "scripts/fplinux_cli/common.py",
    "scripts/fplinux_cli/data_paths.py",
    "scripts/fplinux_cli/source_paths.py",
    "scripts/fplinux_cli/manifests",
    "scripts/fplinux_cli/environment/__init__.py",
    "scripts/fplinux_cli/quality/__init__.py",
    "scripts/fplinux_cli/quality/source_gate.py",
    "scripts/fplinux_cli/device_data/__init__.py",
    "scripts/fplinux_cli/device_data/inputs.py",
    "scripts/fplinux_cli/device_data/store.py",
    "scripts/fplinux_cli/reporting/__init__.py",
    "scripts/fplinux_cli/reporting/run.py",
    "scripts/fplinux_cli/reporting/process.py",
    "scripts/fplinux_cli/runtime/__init__.py",
    "scripts/fplinux_cli/runtime/state.py",
    "scripts/fplinux_cli/runtime/ssh/material.py",
    "scripts/fplinux_cli/workspace/__init__.py",
    "scripts/fplinux_cli/workspace/capture.py",
    "scripts/fplinux_cli/workspace/build_inputs.py",
)
_MATERIALIZED_BUILD_SOURCES = ("scripts/fplinux_cli/alpine/registration.py",)


@dataclass(frozen=True)
class SharedLinuxSources:
    """The staged Linux closure, with its causal files and ordered source operations."""

    files: tuple[WorkspaceFile, ...] = ()
    causal_paths: frozenset[str] = frozenset()
    operations: tuple[tuple[str, str, str], ...] = ()
    generated_projection: bytes = b""


def is_python_cache(path: Path) -> bool:
    """Return whether a repository path is generated Python bytecode."""
    relative = path.relative_to(ROOT)
    return "__pycache__" in relative.parts or path.suffix in {".pyc", ".pyo"}


def add_source_path(
    files: dict[str, Path], path: Path, *, selected_data_root: Path | None = None
) -> None:
    """Add a regular file or a complete source directory to the closure."""
    cache = data_root(ROOT) if selected_data_root is None else selected_data_root
    if source_path_excluded(path, source_root=ROOT, selected_data_root=cache):
        fail(f"required workspace input is inside an excluded data or private tree: {path}")
    if path.is_symlink():
        fail(f"workspace input must not be a symlink: {path}")
    if path.is_file():
        relative = path.relative_to(ROOT).as_posix()
        if not is_python_cache(path):
            files[relative] = path
        return
    if not path.is_dir():
        fail(f"workspace input is missing or not a directory: {path}")
    for child in sorted(path.iterdir()):
        if source_path_excluded(child, source_root=ROOT, selected_data_root=cache):
            continue
        if is_python_cache(child):
            continue
        if child.is_symlink():
            fail(f"workspace input must not be a symlink: {child}")
        if child.is_dir():
            add_source_path(files, child, selected_data_root=cache)
            continue
        if not child.is_file():
            fail(f"workspace input must be a regular file: {child}")
        files[child.relative_to(ROOT).as_posix()] = child


def target_build_source_files(  # noqa: PLR0913 -- target inputs and captured data placement are distinct.
    target: str,
    profile: str | None = None,
    *,
    build_type: str = "release",
    target_config: dict[str, Any] | None = None,
    host_tools: Collection[str] | None = None,
    selected_data_root: Path | None = None,
) -> list[tuple[str, Path]]:
    """Resolve only the selected target/platform build closure."""
    if target_config is None:
        target_config = load_target(target, profile, build_type=build_type)
    platform = load_platform(target_config["platform"])
    target_root = ROOT / "targets" / target
    files: dict[str, Path] = {}
    cache = data_root(ROOT) if selected_data_root is None else selected_data_root
    add_source = partial(add_source_path, files, selected_data_root=cache)

    implementation_sources = (
        *STAGED_BUILD_SOURCES,
        *selected_build_sources(target_config),
        *_MATERIALIZED_BUILD_SOURCES,
    )
    for relative in implementation_sources:
        add_source(ROOT / relative)
    if target_config["linux"]["root"]["kind"] == "initramfs":
        add_source(ROOT / "alpine/ramroot-init.sh")
    rootfs_packages = selected_packages(platform, target_config, root=ROOT)
    selected_bundle_packages = bundle_packages(
        platform,
        target_config,
        rootfs_packages,
        root=ROOT,
    )
    build_packages = aport_build_order((*rootfs_packages, *selected_bundle_packages))
    for package in build_packages:
        add_source(ROOT / "alpine/aports" / package)
    shared_sources = {
        source for package in build_packages for source in shared_aport_sources(package, root=ROOT)
    }
    for source in sorted(shared_sources):
        add_source(source)
    add_source(target_root / "target.toml")
    release_policy = target_release_manifest_path(target)
    if release_policy.exists() or release_policy.is_symlink():
        add_source(release_policy)
    boot = load_boot_producer(ROOT, target_config["platform"])
    for relative in boot.source_paths(target, target_config, platform):
        add_source(ROOT / relative)
    display_source = target_config["display"]["source"]
    if display_source is not None:
        add_source(ROOT / display_source)
    for path in kernel_config_paths(target, target_config, platform):
        add_source(path)
    selected_profile = target_config.get("profile")
    add_source(profile_manifest_path("default"))
    if selected_profile is not None:
        add_source(profile_manifest_path(selected_profile))
    if target_config["uboot"]["kind"] == "full":
        add_source(ROOT / target_config["uboot"]["source"])
        add_source(ROOT / target_config["uboot"]["defconfig"])
        for relative in target_config["uboot"]["patches"]:
            add_source(ROOT / relative)
        for step in target_config["uboot"]["copies"]:
            add_source(ROOT / step["source"])
    for relative in target_config["linux"]["patches"]:
        add_source(target_root / relative)
    for key in ("copies", "appends"):
        for step in target_config["linux"][key]:
            add_source(target_root / step["source"])

    platform_root = ROOT / "platforms" / target_config["platform"]
    add_source(platform_root / "platform.toml")
    for component in ("manifest", "boot", "display", "linux"):
        module = platform_module_path(ROOT, target_config["platform"], component)
        if component in {"manifest", "boot"} or module.exists() or module.is_symlink():
            add_source(module)
    for relative in platform["linux"]["patches"]:
        add_source(ROOT / relative)
    for key in ("copies", "appends"):
        for step in platform["linux"][key]:
            add_source(ROOT / step["source"])
    if host_tools is None:
        host_tools = runtime_host_tools(
            platform, nand_ecc=runtime_needs_nand_ecc(target_config)
        ).values()
    for recipe in selected_host_tool_recipes(platform, host_tools):
        for step in recipe["copies"]:
            add_source(ROOT / step["source"])
        for relative in recipe["patches"]:
            add_source(ROOT / relative)
    for path in runtime_source_files(target, target_config, root=ROOT).values():
        add_source(path)
    return sorted(files.items())


def _linux_source_operations(
    targets: tuple[LinuxTarget, ...],
) -> Iterator[tuple[str, str, str]]:
    """Name the peer operations whose topology participates in a workspace recipe."""
    for target in targets:
        owners: tuple[tuple[Literal["platform", "target"], PurePosixPath, dict[str, Any]], ...] = (
            ("platform", PurePosixPath(), target.platform["linux"]),
            ("target", PurePosixPath("targets") / target.name, target.config["linux"]),
        )
        kinds: tuple[Literal["patch", "copy", "append"], ...] = ("patch", "copy", "append")
        for owner, source_base, linux in owners:
            for kind in kinds:
                yield from linux_declarations(
                    linux, owner=owner, kind=kind, source_base=source_base
                )


def shared_linux_source_files(
    target_config: dict[str, Any],
    sources: dict[str, Any],
    *,
    captured_files: Mapping[str, WorkspaceFile],
    selected_data_root: Path | None = None,
) -> SharedLinuxSources:
    """Capture peer sources once and classify operations from those exact bytes."""
    selected_platform = target_config["platform"]
    platform_path = f"platforms/{selected_platform}/platform.toml"
    platform = _captured_toml(captured_files[platform_path])
    source_lock = platform["linux"]["source_lock"]
    source = source_lock_entry(sources, source_lock)
    source_sha256 = sha256_value(source.get("sha256"), f"source {source_lock} sha256")
    targets = discover_linux_targets(ROOT, sources, source_sha256, platform=selected_platform)
    files: dict[str, Path] = {}
    cache = data_root(ROOT) if selected_data_root is None else selected_data_root
    add_source = partial(add_source_path, files, selected_data_root=cache)
    for target in targets:
        target_root = ROOT / "targets" / target.name
        add_source(target_root / "target.toml")
        display_source = target.config["display"]["source"]
        if display_source is not None:
            add_source(ROOT / display_source)
        platform_name = target.config["platform"]
        add_source(ROOT / "platforms" / platform_name / "platform.toml")
        adapter_source = display_adapter_source(platform_name)
        display_adapter = ROOT / adapter_source
        if adapter_source in captured_files:
            files[adapter_source] = display_adapter
        elif display_adapter.exists() or display_adapter.is_symlink():
            add_source(display_adapter)
        linux_adapter = platform_module_path(ROOT, platform_name, "linux")
        linux_source = linux_adapter.relative_to(ROOT).as_posix()
        if linux_source in captured_files:
            files[linux_source] = linux_adapter
        elif linux_adapter.exists() or linux_adapter.is_symlink():
            add_source(linux_adapter)
    for _operation, relative, _destination in _linux_source_operations(targets):
        add_source(ROOT / relative)
    captured = {
        relative: captured_files[relative]
        if relative in captured_files
        else read_source_file(relative, source_path)
        for relative, source_path in sorted(files.items())
    }
    captured_contents = {
        relative: source_file.contents for relative, source_file in captured.items()
    }
    targets = discover_linux_targets(
        ROOT, sources, source_sha256, platform=selected_platform, captured=captured_contents
    )
    operations = tuple(dict.fromkeys(_linux_source_operations(targets)))
    causal_paths = frozenset(
        relative
        for operation, relative, _destination in operations
        if is_shared_linux_operation(operation)
    )
    selected_boards = [
        target for target in targets if target.config["platform"] == selected_platform
    ]
    generated = shared_panel_projection(selected_boards, captured=captured_contents)
    generated_projection = b""
    if generated:
        generated_projection = canonical_json_bytes(
            {name: sha256_bytes(contents) for name, contents in sorted(generated.items())}
        )
    return SharedLinuxSources(
        tuple(captured.values()), causal_paths, operations, generated_projection
    )


def _captured_toml(source: WorkspaceFile) -> dict[str, Any]:
    """Parse an immutable TOML input while retaining its diagnostic path."""
    try:
        return tomllib.loads(source.contents.decode("utf-8"))
    except tomllib.TOMLDecodeError as error:
        fail(f"invalid TOML in {source.path}: {error}")


def _captured_source_declarations(  # noqa: PLR0913 -- boot and host selections are distinct inputs.
    files: dict[str, WorkspaceFile],
    target: str,
    platform_name: str,
    *,
    uboot_source: str | None,
    nand_ecc: bool,
    profile: str | None,
) -> tuple[dict[str, Any], bytes]:
    """Select source and loader records from the captured checkout bytes."""
    source_file = files["sources.lock.toml"]
    sources = _captured_toml(source_file)
    platform_file = files[f"platforms/{platform_name}/platform.toml"]
    platform = _captured_toml(platform_file)
    target_file = files[f"targets/{target}/target.toml"]
    target_config = _captured_toml(target_file)
    alpine = _captured_toml(files["alpine.lock.toml"])
    source_names = {
        alpine["minirootfs"]["source"],
        platform["linux"]["source_lock"],
        *(
            tool["source_lock"]
            for tool in selected_host_tool_recipes(
                platform, runtime_host_tools(platform, nand_ecc=nand_ecc).values()
            )
        ),
    }
    boot = load_boot_producer(ROOT, platform_name)
    asset_file = files.get(f"platforms/{platform_name}/loader/assets.lock.toml")
    boot_sources, assets = boot.source_declarations(
        sources,
        target_config,
        platform,
        _captured_toml(asset_file) if asset_file is not None else None,
        profile,
    )
    source_names.update(boot_sources)
    for relative, captured in files.items():
        if relative.startswith("alpine/aports/") and relative.endswith("/APKBUILD"):
            source_names.update(aport_source_ids(captured.contents.decode("utf-8")))
    if uboot_source is not None:
        uboot = _captured_toml(files[uboot_source])
        source_names.add(uboot["source"])
    asset_declaration: dict[str, Any] = {"records": assets}
    if asset_file is not None:
        asset_declaration["mode"] = asset_file.mode
    selected = {name: source_lock_entry(sources, name) for name in sorted(source_names)}
    declarations = canonical_json_bytes(
        {
            "sources": {"mode": source_file.mode, "records": selected},
            "assets": asset_declaration,
        }
    )
    return sources, declarations


def capture_current_external_device_data(  # noqa: PLR0913 -- current source and store selections.
    target: str,
    target_config: dict[str, Any],
    *,
    build_type: str,
    cache: Path,
    phone_data: Path | None = None,
    release_context: ReleaseContext | None = None,
) -> dict[str, tuple[firmware_inputs.FirmwareInput, ...]] | None:
    """Select personal inputs only through a current, admitted RAM reader bundle.

    None means the reader identity could not be established; callers that discard
    cached builds must conservatively retain them in that case.
    """
    from fplinux_cli.artifacts.bundles import (  # noqa: PLC0415
        BundleStateError,
        resolve_current_bundle,
        validate_bundle_files,
    )
    from fplinux_cli.build.phone_data import preparation_recipe  # noqa: PLC0415
    from fplinux_cli.build.reuse import build_identity, manifest_matches_identity  # noqa: PLC0415
    from fplinux_cli.device_data.store import phone_store_directory  # noqa: PLC0415
    from fplinux_cli.environment.definition import environment_recipe_digest  # noqa: PLC0415
    from fplinux_cli.environment.state import load_environment_state  # noqa: PLC0415
    from fplinux_cli.runtime.bundle import admit_bundle  # noqa: PLC0415
    from fplinux_cli.runtime.bundle_session import bundle_manifest  # noqa: PLC0415
    from fplinux_cli.runtime.phone_data import (  # noqa: PLC0415
        _phone_data_tools,
        device_data_spec,
    )

    groups = target_config["device_data"]["groups"]
    if not groups:
        return {}
    store = phone_store_directory(target, root=phone_data)
    phone = store / "phone"
    if not phone.exists() and not phone.is_symlink():
        return {}
    try:
        snapshot = target_workspace_snapshot(
            target,
            build_type=build_type,
            include_device_data=False,
            release_context=release_context,
            selected_data_root=cache,
        )
        state = load_environment_state(cache, environment_recipe_digest())
        identity = build_identity(snapshot, state, cache)
        bundle = resolve_current_bundle(cache / "out", target, build_type=build_type)
        manifest = bundle_manifest(bundle)
        if not manifest_matches_identity(manifest, identity):
            return None
        validate_bundle_files(bundle.path, manifest.get("files"))
        admitted = admit_bundle(bundle.path)
        spec = device_data_spec(admitted.root, admitted.runtime)
        if (
            spec is None
            or spec.target != target
            or spec.groups != groups
            or spec.preparation_recipe
            != preparation_recipe(target, target_config, source_root=ROOT)
        ):
            return None
        return firmware_inputs.capture_external_device_data(
            target, groups, root=phone_data, spec=spec, tools=_phone_data_tools(admitted)
        )
    except BundleStateError, OSError, UnicodeError, ValueError, KeyError, TypeError, SystemExit:
        return None


def target_workspace_snapshot(  # noqa: PLR0913 -- target, build context and personal inputs are distinct.
    target: str,
    profile: str | None = None,
    *,
    build_type: str = "release",
    include_device_data: bool = True,
    release_context: ReleaseContext | None = None,
    phone_data: Path | None = None,
    selected_data_root: Path | None = None,
    prepared_firmware: dict[str, tuple[firmware_inputs.FirmwareInput, ...]] | None = None,
) -> WorkspaceSnapshot:
    """Capture selected sources and, by default, locally prepared device data."""
    cache = data_root(ROOT) if selected_data_root is None else selected_data_root
    if release_context is None:
        release_context = current_release_context(ROOT, selected_data_root=cache)
    target_config = load_target(target, profile, build_type=build_type)
    source_snapshot = workspace_snapshot(
        target_build_source_files(
            target,
            profile,
            build_type=build_type,
            target_config=target_config,
            selected_data_root=cache,
        )
    )
    causal_files = {source.path: source for source in source_snapshot.files}
    sources, source_declarations = _captured_source_declarations(
        causal_files,
        target,
        target_config["platform"],
        uboot_source=(
            target_config["uboot"]["source"] if target_config["uboot"]["kind"] == "full" else None
        ),
        nand_ecc=runtime_needs_nand_ecc(target_config),
        profile=target_config.get("profile"),
    )
    linux_sources = shared_linux_source_files(
        target_config, sources, captured_files=causal_files, selected_data_root=cache
    )
    materialized_sources = [
        *_MATERIALIZED_BUILD_SOURCES,
        "sources.lock.toml",
    ]
    asset_lock = f"platforms/{target_config['platform']}/loader/assets.lock.toml"
    if asset_lock in causal_files:
        materialized_sources.append(asset_lock)
    auxiliary_files = [causal_files.pop(relative) for relative in materialized_sources]
    for captured in linux_sources.files:
        relative = captured.path
        if relative in causal_files:
            continue
        if relative in linux_sources.causal_paths:
            causal_files[relative] = captured
        else:
            auxiliary_files.append(captured)
    build_uses_device_data = firmware_inputs.rootfs_receives_firmware(
        root_kind=target_config["linux"]["root"]["kind"],
    )
    captured_groups = {}
    if include_device_data and build_uses_device_data:
        captured_groups = (
            capture_current_external_device_data(
                target,
                target_config,
                build_type=build_type,
                cache=cache,
                phone_data=phone_data,
                release_context=release_context,
            )
            or {}
            if prepared_firmware is None
            else prepared_firmware
        )
    firmware_files = tuple(
        WorkspaceFile(
            firmware_inputs.snapshot_device_data_path(
                target,
                group_name,
                firmware.destination,
            ),
            firmware.contents,
            0o600,
        )
        for group_name, group in captured_groups.items()
        for firmware in group
    )
    card_inputs: tuple[WorkspaceFile, ...] = ()
    if not include_device_data and target_config.get("profile") == "microsd-uboot":
        card_inputs = (WorkspaceFile(".fplinux-release-card", b"1\n", 0o644),)
    snapshot_files = tuple(
        sorted((*causal_files.values(), *firmware_files, *card_inputs), key=lambda item: item.path)
    )
    if len({source.path for source in snapshot_files}) != len(snapshot_files):
        fail("firmware input collides with a build workspace source path")
    platform = load_platform(target_config["platform"])
    rootfs_packages = selected_packages(platform, target_config, root=ROOT)
    selected_bundle_packages = bundle_packages(platform, target_config, rootfs_packages, root=ROOT)
    alpine_graph = canonical_json_bytes(
        {
            "rootfs_packages": rootfs_packages,
            "bundle_packages": selected_bundle_packages,
            "aports": selected_aport_graph((*rootfs_packages, *selected_bundle_packages)),
        }
    )
    recipe_inputs = (
        ("build_type", build_type.encode()),
        ("linux_operations", canonical_json_bytes(linux_sources.operations)),
        ("alpine_graph", alpine_graph),
        ("source_declarations", source_declarations),
        ("generated_linux_files", linux_sources.generated_projection),
    )
    return WorkspaceSnapshot(
        files=snapshot_files,
        recipe=snapshot_recipe(snapshot_files, recipe_inputs),
        auxiliary_files=tuple(auxiliary_files),
        recipe_inputs=recipe_inputs,
        release_context=release_context,
    )
