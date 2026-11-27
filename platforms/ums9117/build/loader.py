# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded as a platform build component.
"""Prepare the UMS9117 loader originals and compiled warm FDL1."""

from __future__ import annotations

import json
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

from fplinux_cli import common
from fplinux_cli.build import inputs as inputs_build
from fplinux_cli.build import process as process_build
from fplinux_cli.build import sources as sources_build
from fplinux_cli.common import fail, replace_file_atomically, sha256_bytes
from fplinux_cli.manifests.source_catalog import acquire_source

if TYPE_CHECKING:
    from collections.abc import Sequence
    from typing import Any

_WARM_FDL1_MEMBERS = (
    "Makefile",
    "channel.c",
    "channel.h",
    "cmd_def.h",
    "common.c",
    "common.h",
    "entry.c",
    "main.c",
    "packet.c",
    "packet.h",
    "sdram_init.c",
    "start.s",
    "ums9117_fdl1.ld",
    "usbio.c",
)


def write_checked(data: bytes, destination: Path, expected: str) -> None:
    """Atomically write bytes that match their declared digest."""
    actual = sha256_bytes(data)
    if actual != expected:
        fail(f"{destination.name} SHA256 mismatch: expected {expected}, got {actual}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    replace_file_atomically(destination, data, 0o600, sync=False)


def _asset_lock_bytes(sources: Sequence[dict[str, Any]]) -> bytes:
    """Encode a self-contained lock retaining source and output integrity pins."""
    license_tag = "SPDX-License-" + "Identifier"
    lines = [f"# {license_tag}: GPL-2.0-only"]
    for source in sources:
        lines.extend(("", "[[source]]"))
        lines.extend(
            f"{field} = {json.dumps(source[field], ensure_ascii=False)}"
            for field in (
                "id",
                "kind",
                "url",
                "sha256",
                "cache_name",
                "license",
                "archive_prefix",
                "patches",
            )
            if field in source
        )
        for output in source["output"]:
            lines.extend(("", "[[source.output]]"))
            lines.extend(
                f"{field} = {json.dumps(output[field], ensure_ascii=False)}"
                for field in ("role", "path", "sha256")
            )
    return ("\n".join(lines) + "\n").encode("utf-8")


def _build_warm_fdl1(
    source: dict[str, Any], archive: Path, output: Path, *, loader_root: Path, jobs: int
) -> bytes:
    """Build in a fresh tree and collect the exact bytes used for upload."""
    patches = [inputs_build.require_file(loader_root / relative) for relative in source["patches"]]
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=output.parent, prefix="warm-fdl1-") as temporary:
        work = Path(temporary)
        sources_build.extract_vendor(
            archive, source["archive_prefix"], list(_WARM_FDL1_MEMBERS), work
        )
        sources_build.apply_patches(work, patches)
        process_build.run(["make", f"-j{jobs}", "TOOLCHAIN=arm-none-eabi", "FDL=1"], cwd=work)
        return inputs_build.require_file(work / "t117_fdl1.bin").read_bytes()


def build_assets(
    sources: Sequence[dict[str, Any]],
    output: Path,
    *,
    loader_root: Path,
    jobs: int,
    lock_output: Path,
) -> dict[str, tuple[str, str]]:
    """Prepare pinned assets and emit the resolved lock delivered beside them."""
    result: dict[str, tuple[str, str]] = {}
    for source in sources:
        archive = acquire_source(common.ROOT, source["source_id"], inputs_build.CACHE)
        data = (
            _build_warm_fdl1(source, archive, output, loader_root=loader_root, jobs=jobs)
            if source["kind"] == "make-archive"
            else archive.read_bytes()
        )
        for item in source["output"]:
            expected = item["sha256"]
            destination = output / item["path"]
            write_checked(data, destination, expected)
            result[item["role"]] = (item["path"], expected)
            process_build.log_message(f"{expected}  {destination}")
    lock_output.parent.mkdir(parents=True, exist_ok=True)
    replace_file_atomically(lock_output, _asset_lock_bytes(sources), 0o600, sync=False)
    return result
