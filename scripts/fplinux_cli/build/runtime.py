# SPDX-License-Identifier: GPL-2.0-only
"""Declare the executable source closure captured with each immutable bundle."""

from __future__ import annotations

from pathlib import PurePosixPath
from textwrap import dedent
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.common import fail
from fplinux_cli.manifests.platform_code import load_platform_module
from fplinux_cli.manifests.values import relative_value

if TYPE_CHECKING:
    from collections.abc import Collection
    from pathlib import Path

_RUNTIME_MODULES = (
    "__init__.py",
    "common.py",
    "data_paths.py",
    "fdt.py",
    "artifacts/__init__.py",
    "artifacts/build_manifest.py",
    "artifacts/card_kit.py",
    "artifacts/release_identity.py",
    "device_data/__init__.py",
    "device_data/formats.py",
    "device_data/cpio.py",
    "device_data/inputs.py",
    "device_data/nand_backup.py",
    "device_data/nand_format.py",
    "device_data/nand_geometry.py",
    "device_data/store.py",
    "manifests/__init__.py",
    "manifests/audio.py",
    "manifests/identity.py",
    "manifests/values.py",
    "runtime/__init__.py",
    "runtime/cli.py",
    "runtime/operations.py",
    "runtime/release_catalog.py",
    "runtime/card.py",
    "runtime/card_access.py",
    "runtime/card-apk-world.sh",
    "runtime/card-inspect.sh",
    "runtime/card-install-verify.sh",
    "runtime/card-progress.sh",
    "runtime/card_media.py",
    "runtime/card_update.py",
    "runtime/card-update-reader.sh",
    "runtime/install-card.sh",
    "runtime/card-slots.sh",
    "runtime/update-card.sh",
    "runtime/data_paths.py",
    "runtime/live.py",
    "runtime/screenshot.py",
    "runtime/workflow.py",
    "runtime/bundle.py",
    "runtime/boot.py",
    "runtime/connection.py",
    "runtime/events.py",
    "runtime/phone_data.py",
    "runtime/ssh/__init__.py",
    "runtime/ssh/commands.py",
    "runtime/ssh/errors.py",
    "runtime/ssh/material.py",
    "runtime/ssh/session.py",
    "runtime/ssh/transfer.py",
    "runtime/ssh/transport.py",
    "runtime/windows/__init__.py",
    "runtime/windows/boot.py",
    "runtime/windows/bundle.py",
    "runtime/windows/host.py",
    "runtime/windows/session.py",
    "runtime/windows/transport.py",
    "runtime/windows_tools.py",
    "runtime/nand_backup.py",
    "runtime/nand_identify.py",
    "runtime/nand_report.py",
    "runtime/nand_stream.py",
    "runtime/state.py",
)
_PREPARATION_MODULES = (
    "device_data/formats.py",
    "device_data/nand_format.py",
    "device_data/nand_geometry.py",
    "device_data/inputs.py",
    "device_data/store.py",
    "device_data/audio_eq.py",
    "device_data/audio_profile.py",
    "device_data/original_files.py",
    "device_data/partitions.py",
    "device_data/prepare.py",
    "device_data/cache.py",
)
_EMMC_MODULES = ("device_data/emmc.py",)
_EMMC_RUNTIME_MODULES = (
    *_EMMC_MODULES,
    "runtime/emmc_files.py",
    "runtime/emmc-files/collect.sh",
)


def adapter_dependencies(
    config: dict[str, Any], *, root: Path, preparation: bool
) -> dict[str, tuple[str, ...]]:
    """Read the selected adapter's delivery contract from the captured source tree."""
    path = root / "platforms" / config["platform"] / "host" / "adapter.py"
    adapter = load_platform_module(path)
    groups = config.get("device_data", {}).get("groups", {}) if preparation else {}
    fitted = preparation and config.get("device_data", {}).get("fitted_prefix") is not None
    dependencies = adapter.runtime_dependencies(groups.keys(), fitted=fitted)
    if not isinstance(dependencies, dict) or set(dependencies) != {"runtime", "preparation"}:
        fail("platform adapter has an invalid runtime dependency declaration")
    result: dict[str, tuple[str, ...]] = {}
    for role, entries in dependencies.items():
        if not isinstance(entries, tuple) or any(not isinstance(entry, str) for entry in entries):
            fail(f"platform adapter {role} dependencies must be a tuple of paths")
        result[role] = tuple(relative_value(entry, "adapter dependency") for entry in entries)
    paths = (*result["runtime"], *result["preparation"])
    if len(set(paths)) != len(paths):
        fail("platform adapter dependencies must be unique")
    return result


def _parser_delivery_path(target: str, filename: object) -> str:
    """Keep parser entry points at the target level in a standalone bundle."""
    source = PurePosixPath(relative_value(filename, "device-data parser"))
    return f"targets/{target}/{source.name}"


def device_data_descriptor(target: str, config: dict[str, Any]) -> dict[str, Any] | None:
    """Describe the selected RAM phone's required data without adding preparation policy."""
    declarations = config.get("device_data", {})
    groups = declarations.get("groups", {})
    if (
        config["linux"]["root"]["kind"] != "initramfs"
        or not groups
        or not (config.get("nand") or config.get("emmc"))
    ):
        return None
    return {
        **{
            role: (
                _parser_delivery_path(target, declarations[role])
                if declarations.get(role) is not None
                else None
            )
            for role in ("parser", "originals_parser")
        },
        "groups": groups,
        "required_groups": declarations.get("required_groups", list(groups)),
        "audio_policy": config["audio_policy"],
        "fitted": declarations.get("fitted_prefix") is not None,
        "ecc_module": (
            f"platforms/{config['platform']}/host/nand_ecc.py"
            if runtime_needs_nand_ecc(config)
            else None
        ),
    }


def fitted_parser(
    target: str, config: dict[str, Any], *, root: Path | None = None
) -> tuple[str, bytes] | None:
    """Bind the manifest's fitted prefix to the standalone runtime parser entry point."""
    declarations = config.get("device_data", {})
    prefix = declarations.get("fitted_prefix")
    if prefix is None:
        return None
    source_root = common.ROOT if root is None else root
    path = source_root / "platforms" / config["platform"] / "host" / "adapter.py"
    adapter = load_platform_module(path)
    module = getattr(adapter, "FITTED_PARSER_MODULE", None)
    if (
        not isinstance(module, str)
        or not module
        or any(not part.isidentifier() for part in module.split("."))
    ):
        fail("platform adapter does not declare a fitted parser module")
    relative = _parser_delivery_path(target, declarations["parser"])
    groups = tuple(sorted(declarations.get("groups", {})))
    contents = dedent('''\
        # SPDX-License-Identifier: GPL-2.0-only
        """Prepare the declared fitted NAND data."""

        from functools import partial

        from {module} import prepare_fitted_data as _prepare_fitted_data

        prepare_fitted_data = partial(
            _prepare_fitted_data, prefix={prefix!r}, groups={groups!r}
        )
        prepare_device_data = prepare_fitted_data
        ''').format(module=module, prefix=prefix, groups=groups)
    return relative, contents.encode("utf-8")


def runtime_host_tools(platform: dict[str, Any], *, nand_ecc: bool) -> dict[str, str]:
    """Select the native tools required by the published runtime roles."""
    tools = dict(platform["host"]["runtime_tools"])
    if not nand_ecc:
        tools.pop("nand_ecc", None)
    elif "nand_ecc" not in tools:
        fail("platform host runtime tools do not declare the NAND ECC role")
    return tools


def runtime_needs_nand_ecc(config: dict[str, Any]) -> bool:
    """Require native ECC only for the selected RAM data-preparation path."""
    return bool(
        config["linux"]["root"]["kind"] == "initramfs"
        and config.get("device_data", {}).get("groups")
        and (config.get("nand") or {}).get("ecc_format")
    )


def selected_host_tool_recipes(
    platform: dict[str, Any], tools: Collection[str]
) -> list[dict[str, Any]]:
    """Resolve every requested native tool before building or capturing its inputs."""
    required = set(tools)
    recipes = [recipe for recipe in platform["host"]["tools"] if recipe["name"] in required]
    missing = required - {recipe["name"] for recipe in recipes}
    if missing:
        fail(f"platform host tools are not declared: {', '.join(sorted(missing))}")
    return recipes


def preparation_source_files(
    target: str, config: dict[str, Any], *, root: Path
) -> dict[str, Path]:
    """Select the Python inputs shared by explicit and automatic data preparation."""
    declarations = config.get("device_data", {})
    groups = declarations.get("groups", {})
    if not groups:
        return {}
    selected = list(_PREPARATION_MODULES)
    if config.get("nand") is not None:
        selected.append("device_data/nand_backup.py")
    if config.get("emmc") is not None:
        selected.extend(_EMMC_MODULES)
    files = {
        f"scripts/fplinux_cli/{name}": root / "scripts/fplinux_cli" / name for name in selected
    }
    for relative in adapter_dependencies(config, root=root, preparation=True)["preparation"]:
        files[relative] = root / relative
    target_root = root / "targets" / target
    parser_sources = set()
    for role in ("parser", "originals_parser"):
        parser = declarations.get(role)
        if parser is None or (role == "parser" and declarations.get("fitted_prefix") is not None):
            continue
        source = target_root / relative_value(parser, "device-data parser")
        parser_sources.add(source)
        files[_parser_delivery_path(target, parser)] = source
    resources = target_root / "device-data"
    if resources.is_dir():
        for source in sorted(resources.rglob("*")):
            if (
                source not in parser_sources
                and source.is_file()
                and "__pycache__" not in source.parts
            ):
                files[source.relative_to(root).as_posix()] = source
    if (config.get("nand") or {}).get("ecc_format"):
        relative = f"platforms/{config['platform']}/host/nand_ecc.py"
        files[relative] = root / relative
    return files


def runtime_source_files(
    target: str, config: dict[str, Any], *, root: Path | None = None
) -> dict[str, Path]:
    """Map delivered paths to their sole build-time source, preserving module ownership."""
    source_root = common.ROOT if root is None else root
    selected = list(_RUNTIME_MODULES)
    if config.get("emmc") is not None:
        selected.extend(_EMMC_RUNTIME_MODULES)
    descriptor = device_data_descriptor(target, config)
    files = {
        f"scripts/fplinux_cli/{name}": source_root / "scripts/fplinux_cli" / name
        for name in selected
    }
    files["fplinux.py"] = source_root / "scripts/fplinux_cli/runtime/bundle_entry.py"
    files["60-fplinux.rules"] = source_root / "common/60-fplinux.rules"
    adapter = f"platforms/{config['platform']}/host/adapter.py"
    files[adapter] = source_root / adapter
    for relative in adapter_dependencies(
        config, root=source_root, preparation=descriptor is not None
    )["runtime"]:
        files[relative] = source_root / relative
    powershell = source_root / "scripts/fplinux_cli/runtime/windows/powershell"
    for source in sorted(powershell.rglob("*.ps1")):
        relative = source.relative_to(powershell).as_posix()
        files[f"common/windows/{relative}"] = source
    if descriptor is not None:
        files.update(preparation_source_files(target, config, root=source_root))
    return files
