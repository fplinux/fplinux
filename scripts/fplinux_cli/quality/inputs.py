# SPDX-License-Identifier: GPL-2.0-only
"""Select the captured inputs that can affect each quality scope."""

from __future__ import annotations

import re
import tomllib
from pathlib import Path, PurePath, PurePosixPath
from typing import TYPE_CHECKING

from fplinux_cli.alpine.selection import shared_aport_sources
from fplinux_cli.alpine.sources import aport_source_ids
from fplinux_cli.common import canonical_json_bytes, fail
from fplinux_cli.manifests.linux import linux_copy_steps
from fplinux_cli.manifests.paths import normalize_profile
from fplinux_cli.quality.formatting.source_formats import (
    is_posix_shell_fragment,
    is_shell_source_path,
    shell_dialect,
    source_format_kind,
)

from .receipts import check_closure_entries_digest
from .scopes import SOURCE_CHECK_SCOPES, is_project_c_source

if TYPE_CHECKING:
    from collections.abc import Mapping

    from fplinux_cli.workspace.capture import WorkspaceFile, WorkspaceSnapshot


_QUOTED_C_INCLUDE = re.compile(rb'^\s*#\s*include\s*"([^"\n]+)"', re.MULTILINE)


_PRETTIER_CONFIGURATION_NAMES = frozenset(
    {
        ".prettierrc",
        ".prettierrc.cjs",
        ".prettierrc.cts",
        ".prettierrc.js",
        ".prettierrc.json",
        ".prettierrc.json5",
        ".prettierrc.mjs",
        ".prettierrc.mts",
        ".prettierrc.toml",
        ".prettierrc.ts",
        ".prettierrc.yaml",
        ".prettierrc.yml",
        "prettier.config.cjs",
        "prettier.config.cts",
        "prettier.config.js",
        "prettier.config.mjs",
        "prettier.config.mts",
        "prettier.config.ts",
    }
)


_EXECUTABLE_PRETTIER_CONFIGURATION_NAMES = frozenset(
    name
    for name in _PRETTIER_CONFIGURATION_NAMES
    if Path(name).suffix in {".cjs", ".cts", ".js", ".mjs", ".mts", ".ts"}
)


_MANIFEST_IMPLEMENTATION = frozenset(
    {
        "scripts/fplinux_cli/device_data/nand_geometry.py",
        "scripts/fplinux_cli/manifests/__init__.py",
        "scripts/fplinux_cli/manifests/assets.py",
        "scripts/fplinux_cli/manifests/audio.py",
        "scripts/fplinux_cli/manifests/display.py",
        "scripts/fplinux_cli/manifests/identity.py",
        "scripts/fplinux_cli/manifests/kernel.py",
        "scripts/fplinux_cli/manifests/linux.py",
        "scripts/fplinux_cli/manifests/source_catalog.py",
        "scripts/fplinux_cli/manifests/paths.py",
        "scripts/fplinux_cli/manifests/platform_code.py",
        "scripts/fplinux_cli/manifests/platforms.py",
        "scripts/fplinux_cli/manifests/profiles.py",
        "scripts/fplinux_cli/manifests/releases.py",
        "scripts/fplinux_cli/manifests/targets.py",
        "scripts/fplinux_cli/manifests/values.py",
    }
)


_CHECK_IMPLEMENTATION = _MANIFEST_IMPLEMENTATION | frozenset(
    {
        "scripts/fplinux_cli/quality/source.py",
        "scripts/fplinux_cli/quality/source_commands.py",
        "scripts/fplinux_cli/quality/markdown_links.py",
        "scripts/fplinux_cli/quality/userspace_c.py",
        "scripts/fplinux_cli/__init__.py",
        "scripts/fplinux_cli/common.py",
        "scripts/fplinux_cli/data_paths.py",
        "scripts/fplinux_cli/source_paths.py",
        "scripts/fplinux_cli/alpine/__init__.py",
        "scripts/fplinux_cli/alpine/registration.py",
        "scripts/fplinux_cli/alpine/lock.py",
        "scripts/fplinux_cli/alpine/selection.py",
        "scripts/fplinux_cli/alpine/aports.py",
        "scripts/fplinux_cli/alpine/sources.py",
        "scripts/fplinux_cli/alpine/recipes.py",
        "scripts/fplinux_cli/build/inputs.py",
        "scripts/fplinux_cli/workspace/__init__.py",
        "scripts/fplinux_cli/workspace/capture.py",
        "scripts/fplinux_cli/environment/__init__.py",
        "scripts/fplinux_cli/environment/definition.py",
        "scripts/fplinux_cli/quality/__init__.py",
        "scripts/fplinux_cli/quality/source_gate.py",
        "scripts/fplinux_cli/quality/scopes.py",
        "scripts/fplinux_cli/quality/testing.py",
        "scripts/fplinux_cli/quality/host_testing.py",
        "scripts/fplinux_cli/dependencies/__init__.py",
        "scripts/fplinux_cli/dependencies/inputs.py",
        "scripts/fplinux_cli/quality/runtime.py",
        "scripts/fplinux_cli/reporting/__init__.py",
        "scripts/fplinux_cli/reporting/run.py",
        "scripts/fplinux_cli/reporting/process.py",
        "scripts/fplinux_cli/quality/formatting/__init__.py",
        "scripts/fplinux_cli/quality/formatting/canonical.py",
        "scripts/fplinux_cli/quality/formatting/canonical_json.py",
        "scripts/fplinux_cli/quality/formatting/canonical_json_tree.mjs",
        "scripts/fplinux_cli/quality/formatting/canonical_text.py",
        "scripts/fplinux_cli/quality/formatting/canonical_toml.py",
        "scripts/fplinux_cli/quality/formatting/canonical_yaml.py",
        "scripts/fplinux_cli/quality/formatting/source_formats.py",
    }
)


_KERNEL_IMPLEMENTATION = _MANIFEST_IMPLEMENTATION | frozenset(
    {
        "scripts/fplinux_cli/__init__.py",
        "scripts/fplinux_cli/common.py",
        "scripts/fplinux_cli/data_paths.py",
        "scripts/fplinux_cli/templates.py",
        "scripts/fplinux_cli/build/__init__.py",
        "scripts/fplinux_cli/build/display.py",
        "scripts/fplinux_cli/build/environment.py",
        "scripts/fplinux_cli/build/device_tree.py",
        "scripts/fplinux_cli/build/bootstrap/__init__.py",
        "scripts/fplinux_cli/build/bootstrap/result.py",
        "scripts/fplinux_cli/build/bootstrap/source.py",
        "scripts/fplinux_cli/build/bootstrap/stage.py",
        "scripts/fplinux_cli/build/bootstrap/verify.py",
        "scripts/fplinux_cli/build/identity.py",
        "scripts/fplinux_cli/build/machine-binding.txt.in",
        "scripts/fplinux_cli/build/inputs.py",
        "scripts/fplinux_cli/build/process.py",
        "scripts/fplinux_cli/build/sources.py",
        "scripts/fplinux_cli/environment/downloads.py",
        "scripts/fplinux_cli/fdt.py",
        "scripts/fplinux_cli/build/kernel/__init__.py",
        "scripts/fplinux_cli/build/kernel/configuration.py",
        "scripts/fplinux_cli/build/kernel/display.py",
        "scripts/fplinux_cli/build/kernel/prepare.py",
        "scripts/fplinux_cli/build/kernel/projection.py",
        "scripts/fplinux_cli/build/kernel/state.py",
        "scripts/fplinux_cli/build/storage/__init__.py",
        "scripts/fplinux_cli/build/storage/layout.py",
        "scripts/fplinux_cli/workspace/__init__.py",
        "scripts/fplinux_cli/workspace/capture.py",
        "scripts/fplinux_cli/quality/__init__.py",
        "scripts/fplinux_cli/quality/kernel_patches.py",
        "scripts/fplinux_cli/quality/kernel/__init__.py",
        "scripts/fplinux_cli/quality/kernel/__main__.py",
        "scripts/fplinux_cli/quality/kernel/contexts.py",
        "scripts/fplinux_cli/quality/kernel/analysis.py",
        "scripts/fplinux_cli/quality/kernel/runtime.py",
        "scripts/fplinux_cli/quality/kernel/workers.py",
        "scripts/fplinux_cli/reporting/__init__.py",
        "scripts/fplinux_cli/reporting/run.py",
        "scripts/fplinux_cli/reporting/process.py",
    }
)


def _is_shell_source(file: WorkspaceFile) -> bool:
    if is_posix_shell_fragment(file.path):
        return True
    if not is_shell_source_path(file.path):
        return False
    first_line = file.contents.splitlines()[:1]
    if not first_line:
        return False
    return shell_dialect(first_line[0]) is not None


def _is_prettier_configuration(path: str) -> bool:
    if PurePath(path).parts[:1] == ("site",):
        return False
    name = Path(path).name
    return (
        name in {".gitignore", ".prettierignore", "package.yaml"}
        or name in _PRETTIER_CONFIGURATION_NAMES
    )


def _source_scope_uses_file(scope: str, file: WorkspaceFile) -> bool:  # noqa: RET503 -- fail exits.
    """Return whether one captured file can affect the selected source scope."""
    path = PurePath(file.path)
    name = path.name
    suffix = path.suffix
    parts = path.parts
    if file.path in _CHECK_IMPLEMENTATION:
        return True
    if scope in {
        "source",
        "docs",
        "spelling",
        "secrets",
        "licenses",
        "python",
    }:
        return True
    if scope == "metadata":
        return (
            source_format_kind(file.path) in {"toml", "json", "yaml", "javascript"}
            or suffix == ".ini"
            or name == ".editorconfig"
            or _is_prettier_configuration(file.path)
        )
    if scope == "shell":
        return _is_shell_source(file) or name in {".editorconfig", ".shellcheckrc"}
    if scope == "alpine":
        return (
            file.path
            in {"alpine.lock.toml", "alpine/abuild.conf", "profiles/default/profile.toml"}
            or (len(parts) == 3 and parts[0] == "targets" and name == "target.toml")
            or (len(parts) == 3 and parts[0] == "platforms" and name == "platform.toml")
            or (
                len(parts) == 4
                and parts[0] == "platforms"
                and parts[2:] in {("build", "manifest.py"), ("loader", "assets.lock.toml")}
            )
            or (len(parts) == 4 and parts[:2] == ("alpine", "aports") and name == "APKBUILD")
        )
    if scope == "c":
        return (
            name in {".clang-format", ".clang-format-ignore", "_clang-format"}
            or file.path
            in {
                "lib/fplinux/fplinux-ui-profile.json",
                "scripts/fplinux_ui_profile.py",
                "scripts/fplinux_activity.py",
            }
            or (len(parts) == 3 and parts[0] == "targets" and name == "target.toml")
            or (len(parts) == 3 and parts[0] == "platforms" and name == "platform.toml")
        )
    fail(f"check scope does not support a source closure: {scope}")


def _display_manifest_sources(display: object) -> set[str]:
    """Return the panel profile explicitly named by one target manifest."""
    if not isinstance(display, dict):
        return set()
    panel = display.get("panel")
    return {panel} if isinstance(panel, str) else set()


def _c_scope_paths(snapshot: WorkspaceSnapshot) -> set[str]:
    """Resolve C sources, quoted headers and target panel validation inputs."""
    by_path = {file.path: file for file in snapshot.files}
    selected = {file.path for file in snapshot.files if _source_scope_uses_file("c", file)}
    for file in snapshot.files:
        path = PurePath(file.path)
        if is_project_c_source(path):
            selected.add(file.path)
        if path.suffix in {".c", ".h"} and "bootstrap" in path.parts:
            selected.add(file.path)

    for file in snapshot.files:
        path = PurePath(file.path)
        if len(path.parts) != 3 or (path.parts[0], path.name) != ("targets", "target.toml"):
            continue
        try:
            manifest = tomllib.loads(file.contents.decode("utf-8"))
        except UnicodeDecodeError, tomllib.TOMLDecodeError:
            continue
        selected.update(_display_manifest_sources(manifest.get("display")))

    pending = list(selected)
    while pending:
        relative = pending.pop()
        source = by_path.get(relative)
        if source is None or PurePath(relative).suffix not in {".c", ".h"}:
            continue
        for raw_include in _QUOTED_C_INCLUDE.findall(source.contents):
            try:
                include = raw_include.decode("utf-8")
            except UnicodeDecodeError:
                continue
            candidates = (
                (PurePath(relative).parent / include).as_posix(),
                PurePath(include).as_posix(),
            )
            for candidate in candidates:
                if candidate in by_path and candidate not in selected:
                    selected.add(candidate)
                    pending.append(candidate)
                    break
    return selected


def _linux_manifest_sources(
    linux: object, *, base: PurePath, captured: Mapping[str, bytes]
) -> set[str]:
    """Select captured Linux sources through the same overlay copy normalization."""
    if not isinstance(linux, dict):
        return set()
    selected: set[str] = set()
    for key in ("defconfig", "config_fragment"):
        value = linux.get(key)
        if isinstance(value, str):
            selected.add((base / value).as_posix())
    patches = linux.get("patches")
    if isinstance(patches, list):
        selected.update((base / patch).as_posix() for patch in patches if isinstance(patch, str))
    copies = linux_copy_steps(
        linux.get("copies", []),
        linux.get("overlay"),
        "captured linux",
        root=Path(),
        source_base=PurePosixPath(base.as_posix()),
        captured=captured,
    )
    selected.update((base / step["source"]).as_posix() for step in copies)
    appends = linux.get("appends")
    if isinstance(appends, list):
        selected.update(
            (base / source).as_posix()
            for step in appends
            if isinstance(step, dict) and isinstance((source := step.get("source")), str)
        )
    return selected


def _kernel_scope_paths(
    snapshot: WorkspaceSnapshot, profile: str | None = None, *, build_type: str = "release"
) -> set[str]:
    """Resolve the selected global profile and every board's Linux inputs."""
    profile = normalize_profile(profile)
    by_path = {file.path: file for file in snapshot.files}
    captured = {relative: source.contents for relative, source in by_path.items()}
    selected = {
        file.path
        for file in snapshot.files
        if file.path in _KERNEL_IMPLEMENTATION or file.path == "sources.lock.toml"
    }
    selected.add(f"profiles/{profile or 'default'}/profile.toml")
    target_manifests = [
        file
        for file in snapshot.files
        if (path := PurePath(file.path)).parts[:1] == ("targets",)
        and len(path.parts) == 3
        and path.name == "target.toml"
    ]
    for target_manifest in target_manifests:
        target_path = PurePath(target_manifest.path)
        selected.add(target_manifest.path)
        try:
            target_data = tomllib.loads(target_manifest.contents.decode("utf-8"))
        except UnicodeDecodeError, tomllib.TOMLDecodeError:
            continue
        selected.update(_display_manifest_sources(target_data.get("display")))
        selected.update(
            _linux_manifest_sources(
                target_data.get("linux"), base=target_path.parent, captured=captured
            )
        )
        platform = target_data.get("platform")
        if not isinstance(platform, str):
            continue
        platform_path = PurePath("platforms") / platform / "platform.toml"
        platform_build = ("platforms", platform, "build")
        selected.update(
            file.path
            for file in snapshot.files
            if PurePath(file.path).parts[:3] == platform_build
            and PurePath(file.path).suffix == ".py"
        )
        platform_manifest = by_path.get(platform_path.as_posix())
        if platform_manifest is None:
            continue
        selected.add(platform_manifest.path)
        try:
            platform_data = tomllib.loads(platform_manifest.contents.decode("utf-8"))
        except UnicodeDecodeError, tomllib.TOMLDecodeError:
            continue
        linux = platform_data.get("linux")
        selected.update(_linux_manifest_sources(linux, base=PurePath(), captured=captured))
        if isinstance(linux, dict) and isinstance(linux.get("build_types"), dict):
            fragment = linux["build_types"].get(build_type)
            if isinstance(fragment, str):
                selected.add(fragment)
    return selected


def _alpine_scope_entries(snapshot: WorkspaceSnapshot) -> list[tuple[str, bytes, int]]:
    """Include materialized local sources and only the originals read by native lint."""
    by_path = {file.path: file for file in snapshot.files}
    selected = {file.path for file in snapshot.files if _source_scope_uses_file("alpine", file)}
    for file in snapshot.files:
        path = PurePath(file.path)
        if len(path.parts) != 3 or (path.parts[0], path.name) != ("targets", "target.toml"):
            continue
        try:
            manifest = tomllib.loads(file.contents.decode("utf-8"))
        except UnicodeDecodeError, tomllib.TOMLDecodeError:
            continue
        selected.update(_display_manifest_sources(manifest.get("display")))
    source_ids: set[str] = set()
    for file in snapshot.files:
        path = PurePosixPath(file.path)
        if (
            len(path.parts) == 4
            and path.parts[0] == "platforms"
            and path.parts[2:]
            == (
                "loader",
                "assets.lock.toml",
            )
        ):
            try:
                assets = tomllib.loads(file.contents.decode("utf-8"))
            except UnicodeDecodeError, tomllib.TOMLDecodeError:
                continue
            source_ids.update(
                source
                for record in assets.values()
                if isinstance(record, dict) and isinstance((source := record.get("source")), str)
            )
        if path.parts[:2] != ("alpine", "aports"):
            continue
        selected.add(file.path)
        if path.name == "APKBUILD":
            template = file.contents.decode()
            source_ids.update(aport_source_ids(template))
            selected.update(
                source.as_posix()
                for source in shared_aport_sources(path.parent.name, Path(), template=template)
            )
    if "alpine/aports/fplinux-ui/APKBUILD" in by_path:
        selected.add("package-lock.json")
    entries = [
        (file.path, file.contents, file.mode) for file in snapshot.files if file.path in selected
    ]
    if source_ids:
        source_file = by_path.get("sources.lock.toml")
        if source_file is None:
            fail("native Alpine lint has no captured source catalogue")
        sources = tomllib.loads(source_file.contents.decode())
        records = {name: sources[name] for name in sorted(source_ids)}
        entries.append(
            ("sources.lock.toml#selected-sources", canonical_json_bytes(records), source_file.mode)
        )
    return entries


def check_scope_closure_digest(
    scope: str,
    snapshot: WorkspaceSnapshot,
    *,
    profile: str | None = None,
    build_type: str = "release",
) -> str:
    """Hash only captured files that can affect one exact check scope."""
    if scope == "alpine":
        return check_closure_entries_digest(_alpine_scope_entries(snapshot))
    if scope == "tests":
        selected = list(snapshot.files)
    elif scope == "kernel":
        paths = _kernel_scope_paths(snapshot, profile, build_type=build_type)
        selected = [file for file in snapshot.files if file.path in paths]
    elif scope == "c":
        paths = _c_scope_paths(snapshot)
        selected = [file for file in snapshot.files if file.path in paths]
    elif scope in SOURCE_CHECK_SCOPES:
        broaden = (
            scope == "metadata"
            and any(
                Path(file.path).name in _EXECUTABLE_PRETTIER_CONFIGURATION_NAMES
                and PurePath(file.path).parts[:1] != ("site",)
                for file in snapshot.files
            )
        ) or (
            scope == "shell"
            and any(
                file.path == ".shellcheckrc" and b"external-sources=true" in file.contents
                for file in snapshot.files
            )
        )
        selected = [
            file for file in snapshot.files if broaden or _source_scope_uses_file(scope, file)
        ]
    else:
        fail(f"check scope does not support receipts: {scope}")
    if not selected:
        fail(f"check scope has an empty causal closure: {scope}")
    return check_closure_entries_digest(
        [(file.path, file.contents, file.mode) for file in selected]
    )
