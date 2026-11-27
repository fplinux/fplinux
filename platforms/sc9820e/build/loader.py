# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded as a platform build component.
"""Build the SC9820E RAM download chain from pinned source archives."""

from __future__ import annotations

import importlib.util
import json
import shutil
import struct
import tarfile
import tempfile
from dataclasses import asdict, dataclass
from pathlib import Path, PurePosixPath
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.artifacts import records
from fplinux_cli.build import environment as build_env
from fplinux_cli.build import inputs as inputs_build
from fplinux_cli.build import process as process_build
from fplinux_cli.build import sources as sources_build
from fplinux_cli.build.bootstrap import source as bootstrap_source
from fplinux_cli.common import canonical_json_bytes, fail, replace_file_atomically, sha256_bytes
from fplinux_cli.manifests.source_catalog import acquire_source, source_build_metadata
from fplinux_cli.manifests.values import (
    basename_value,
    nonempty_string,
    relative_value,
    sha256_value,
)

if TYPE_CHECKING:
    from fplinux_cli.build.bootstrap.stage import BootRecipe

_RECEIPT_NAME = ".fplinux-loader-receipt.json"
_OUTPUTS = (
    "fdl1.bin",
    "fdl2.bin",
    "sml.bin",
    "fdl1.elf",
    "fdl2.elf",
    "sml.elf",
    "fdl1.map",
    "fdl2.map",
    "sml.map",
)


@dataclass(frozen=True)
class LoaderSource:
    """One pinned source archive shared by build, dependency and source delivery."""

    role: str
    source_lock: str
    url: str
    sha256: str
    cache_name: str
    archive_prefix: str


@dataclass(frozen=True)
class LoaderBuildInputs:
    """The boot configuration and the card sources selected for this loader build."""

    boot: BootRecipe
    card_sources: tuple[Path, ...]


def loader_sources(build: dict[str, Any], sources: dict[str, Any]) -> tuple[LoaderSource, ...]:
    """Resolve the selected first stage, board initializer and secure monitor archives."""
    result = []
    for role in ("fdl1", "fdl2", "sml"):
        name = basename_value(build[f"{role}_source"], f"loader build {role}_source")
        source = source_build_metadata(name, sources.get(name))
        url = nonempty_string(source.get("archive_url"), f"loader source {name} archive_url")
        if not url.startswith("https://"):
            fail(f"loader source {name} archive_url must use HTTPS")
        prefix = relative_value(
            source.get("archive_prefix"), f"loader source {name} archive_prefix"
        )
        result.append(
            LoaderSource(
                role=role,
                source_lock=name,
                url=url,
                sha256=sha256_value(
                    source.get("archive_sha256"), f"loader source {name} archive_sha256"
                ),
                cache_name=source["destination"].removeprefix("downloads/"),
                archive_prefix=prefix,
            )
        )
    return tuple(result)


def card_source_paths(target_config: dict[str, Any]) -> tuple[Path, ...]:
    """Select the sources copied into the card profile's FDL2 build."""
    if target_config["uboot"]["kind"] != "fdl2":
        return ()
    return tuple(
        inputs_build.root_source(relative)
        for relative in (
            "platforms/sc9820e/uboot/sc9820e-card.c",
            "platforms/sc9820e/uboot/sc9820e-sd.c",
            "platforms/sc9820e/uboot/sc9820e-sd.h",
            "platforms/shared/uboot/fplinux-card-fit.h",
            "platforms/shared/bootstrap/fplinux-boot-session.h",
        )
    )


def _recipe(
    recipe: BootRecipe,
    selected: tuple[LoaderSource, ...],
    target_source: Path,
    card_sources: tuple[Path, ...],
) -> str:
    target_config = recipe.target_config
    loader = target_config["loader"]
    environment_recipe, environment_content = inputs_build.environment_identity()
    implementation = {}
    for module in (
        common,
        records,
        build_env,
        inputs_build,
        process_build,
        sources_build,
        bootstrap_source,
    ):
        module_path = module.__file__
        if module_path is None:
            fail(f"RAM-loader build module has no source file: {module.__name__}")
        implementation[module.__name__] = common.sha256_file(Path(module_path))
    manifest = {
        "target": recipe.target,
        "sources": [asdict(source) for source in selected],
        "target_source": bootstrap_source.bootstrap_tree_entries(target_source),
        "placement": {
            "fdl1": loader["fdl1_load"],
            "fdl2": loader["fdl2_load"],
            "sml": loader["sml_load"],
            "entry": target_config["bootstrap"]["layout"]["entry_load"],
        },
        "environment": {"source_recipe": environment_recipe, "content": environment_content},
        "source_date_epoch": build_env.SOURCE_DATE_EPOCH,
        "implementation": implementation,
        "producer": common.sha256_file(Path(__file__)),
    }
    if card_sources:
        manifest["card"] = {
            "layout": target_config["layout"],
            "source": {
                path.relative_to(common.ROOT).as_posix(): common.sha256_file(
                    inputs_build.require_file(path)
                )
                for path in card_sources
            },
        }
    return sha256_bytes(canonical_json_bytes(manifest))


def _receipt(recipe: str, output: Path) -> dict[str, object]:
    return {
        "recipe": recipe,
        "outputs": {
            name: records.regular_file_record(output / name, "RAM-loader output", ValueError)
            for name in _OUTPUTS
        },
    }


def _cache_hit(recipe: str, output: Path) -> bool:
    try:
        return records.receipt_matches(output / _RECEIPT_NAME, _receipt(recipe, output))
    except ValueError:
        return False


def _extract_source(source: LoaderSource, destination: Path) -> Path:
    archive = acquire_source(common.ROOT, source.source_lock, inputs_build.CACHE)
    prefix = PurePosixPath(source.archive_prefix)
    with tarfile.open(archive, "r:gz") as stream:
        members = []
        for member in stream.getmembers():
            path = PurePosixPath(member.name)
            if path.is_absolute() or ".." in path.parts or not path.is_relative_to(prefix):
                fail(f"unexpected RAM-loader archive member: {member.name}")
            relative = path.relative_to(prefix).as_posix()
            if source.role == "fdl1" and relative in {
                "imgheaderinsert",
                "secure/sansa/lib/libdx_sbrom.a",
            }:
                continue
            members.append(member)
        stream.extractall(destination, members=members, filter="data")
    return inputs_build.require_directory(destination / source.archive_prefix)


def _elf_entry(path: Path, *, bits: int, machine: int, expected: int) -> None:
    header = inputs_build.require_file(path).read_bytes()[:64]
    elf_class = 2 if bits == 64 else 1
    if (
        len(header) < 64
        or header[:6] != b"\x7fELF" + bytes((elf_class, 1))
        or struct.unpack_from("<H", header, 18)[0] != machine
        or struct.unpack_from("<Q" if bits == 64 else "<I", header, 24)[0] != expected
    ):
        fail(f"RAM-loader ELF entry or architecture differs from target placement: {path.name}")


def _dhtb(payload: bytes) -> bytes:
    if not payload or len(payload) > 0xFFFFFFFF:
        fail("RAM-loader payload must have a non-empty 32-bit size")
    header = bytearray(512)
    header[:8] = b"DHTB\x01\0\0\0"
    header[8:40] = bytes.fromhex(sha256_bytes(payload))
    struct.pack_into("<I", header, 0x30, len(payload))
    return bytes(header) + payload


def _collect_output(
    role: str,
    artifacts: tuple[Path, Path, Path],
    destination: Path,
    target_config: dict[str, Any],
) -> None:
    elf, binary, map_file = artifacts
    loader = target_config["loader"]
    bits, machine = (32, 40) if role == "fdl2" else (64, 183)
    entry = loader[f"{role}_load"] + (0 if role == "sml" else 512)
    _elf_entry(elf, bits=bits, machine=machine, expected=entry)
    payload = inputs_build.require_file(binary).read_bytes()
    if not payload:
        fail(f"source-built RAM-loader is empty: {role}")
    (destination / f"{role}.bin").write_bytes(payload if role == "sml" else _dhtb(payload))
    shutil.copyfile(elf, destination / f"{role}.elf")
    shutil.copyfile(inputs_build.require_file(map_file), destination / f"{role}.map")


def _build_chain(
    inputs: LoaderBuildInputs,
    selected: tuple[LoaderSource, ...],
    target_source: Path,
    temporary: Path,
    *,
    jobs: int,
) -> Path:
    board_path = inputs_build.require_file(target_source / "build.py")
    spec = importlib.util.spec_from_file_location("fplinux_target_loader", board_path)
    if spec is None or spec.loader is None:
        fail(f"cannot load target RAM-loader build recipe: {board_path}")
    board = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(board)

    output = temporary / "publish"
    output.mkdir()
    for source_pin in selected:
        role = source_pin.role
        source = _extract_source(source_pin, temporary / role)
        artifacts = board.build_stage(
            role,
            source,
            temporary / f"{role}-build",
            inputs,
            jobs=jobs,
        )
        _collect_output(role, artifacts, output, inputs.boot.target_config)
    for artifact in output.iterdir():
        artifact.chmod(0o644)
    return output


def _write_asset_lock(
    path: Path,
    recipe: str,
    selected: tuple[LoaderSource, ...],
    outputs: dict[str, tuple[str, str]],
) -> None:
    license_tag = "SPDX-License-" + "Identifier"
    lines = [f"# {license_tag}: GPL-2.0-only", f"recipe = {json.dumps(recipe)}"]
    for source in selected:
        relative, digest = outputs[source.role]
        lines.extend(("", "[[source]]"))
        for field, value in (
            ("role", source.role),
            ("url", source.url),
            ("archive_sha256", source.sha256),
            ("path", relative),
            ("sha256", digest),
        ):
            lines.append(f"{field} = {json.dumps(value)}")
    replace_file_atomically(path, ("\n".join(lines) + "\n").encode(), 0o644, sync=False)


def build_loaders(
    boot: BootRecipe,
    *,
    work: Path,
    jobs: int,
    lock_output: Path,
) -> dict[str, tuple[str, str]]:
    """Build or reuse the source chain and publish the three ready-to-upload assets."""
    if jobs < 1:
        fail("RAM-loader build jobs must be positive")
    build = boot.target_config["loader"]["build"]
    selected = loader_sources(build, boot.sources)
    target_source = inputs_build.require_directory(
        inputs_build.target_source(boot.target, build["source"])
    )
    card_sources = card_source_paths(boot.target_config)
    build_inputs = LoaderBuildInputs(boot, card_sources)
    recipe = _recipe(boot, selected, target_source, card_sources)
    output = work / "loaders"
    if not _cache_hit(recipe, output):
        work.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=work, prefix="loaders-") as temporary:
            staging = _build_chain(
                build_inputs,
                selected,
                target_source,
                Path(temporary),
                jobs=jobs,
            )
            records.write_canonical_json(
                staging / _RECEIPT_NAME, _receipt(recipe, staging), mode=0o644
            )
            if output.exists() or output.is_symlink():
                inputs_build.require_directory(output)
                shutil.rmtree(output)
            staging.replace(output)
    if not _cache_hit(recipe, output):
        fail("source-built RAM-loader receipt is not reusable")
    assets = work / "assets"
    assets.mkdir(parents=True, exist_ok=True)
    result = {}
    for role in ("fdl1", "fdl2", "sml"):
        relative = f"{role}.bin"
        data = inputs_build.require_file(output / relative).read_bytes()
        replace_file_atomically(assets / relative, data, 0o644, sync=False)
        result[role] = (relative, sha256_bytes(data))
    _write_asset_lock(lock_output, recipe, selected, result)
    return result
