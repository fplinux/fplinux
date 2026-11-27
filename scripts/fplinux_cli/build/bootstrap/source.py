# SPDX-License-Identifier: GPL-2.0-only
"""Hash boot recipe inputs copied or executed in the selected workspace."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.build.inputs import require_directory, require_file, root_source
from fplinux_cli.common import fail, sha256_file

if TYPE_CHECKING:
    from collections.abc import Iterable
    from pathlib import Path

BOOTSTRAP_IMPLEMENTATION = (
    "scripts/fplinux_cli/common.py",
    "scripts/fplinux_cli/build/device_tree.py",
    "scripts/fplinux_cli/build/environment.py",
    "scripts/fplinux_cli/build/inputs.py",
    "scripts/fplinux_cli/build/process.py",
    "scripts/fplinux_cli/build/bootstrap/__init__.py",
    "scripts/fplinux_cli/build/bootstrap/result.py",
    "scripts/fplinux_cli/build/bootstrap/source.py",
    "scripts/fplinux_cli/build/bootstrap/stage.py",
    "scripts/fplinux_cli/build/bootstrap/verify.py",
    "scripts/fplinux_cli/alpine/rootfs_state.py",
    "scripts/fplinux_cli/fdt.py",
    "scripts/fplinux_cli/manifests/platform_code.py",
)


def implementation_digests(paths: Iterable[str]) -> dict[str, str]:
    """Hash the producer implementation staged for this bootstrap."""
    return {relative: sha256_file(require_file(root_source(relative))) for relative in paths}


def bootstrap_tree_entries(source: Path) -> list[dict[str, int | str]]:
    """Describe the bytes and modes copied from one source tree."""
    source = require_directory(source)
    entries: list[dict[str, int | str]] = [
        {"path": ".", "type": "directory", "mode": source.stat().st_mode & 0o777}
    ]
    for path in sorted(source.rglob("*")):
        relative = path.relative_to(source).as_posix()
        if path.is_dir():
            entries.append(
                {
                    "path": relative,
                    "type": "directory",
                    "mode": path.stat().st_mode & 0o777,
                }
            )
        elif path.is_file():
            entries.append(
                {
                    "path": relative,
                    "type": "file",
                    "mode": path.stat().st_mode & 0o777,
                    "sha256": sha256_file(path),
                }
            )
        else:
            fail(f"bootstrap source entry is not a regular file or directory: {path}")
    return entries
