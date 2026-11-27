# SPDX-License-Identifier: GPL-2.0-only
"""Retain the selected loader archives' original license files."""

from __future__ import annotations

import io
import tarfile
from typing import TYPE_CHECKING, Any

from fplinux_cli.common import fail

if TYPE_CHECKING:
    from collections.abc import Sequence


def collect_notices(
    records: Sequence[dict[str, Any]], files: dict[str, bytes]
) -> dict[str, bytes]:
    """Extract the board initializer and secure monitor license files."""
    notices = {}
    for source in records:
        role = source["role"]
        if role == "fdl1":
            continue
        member = f"upstream/{source['cache_name']}"
        with tarfile.open(fileobj=io.BytesIO(files[member])) as archive:
            if role == "fdl2":
                prefix = f"{source['archive_prefix']}/Licenses/"
                selected = [
                    item
                    for item in archive.getmembers()
                    if item.isfile() and item.name.startswith(prefix)
                ]
                if not selected:
                    fail("RAM board initializer license files are missing")
            else:
                prefix = f"{source['archive_prefix']}/"
                selected = [
                    item
                    for item in archive.getmembers()
                    if item.isfile() and item.name == f"{prefix}docs/license.rst"
                ]
                if not selected:
                    fail("RAM secure monitor license is missing")
            for item in selected:
                stream = archive.extractfile(item)
                if stream is None:
                    fail(f"RAM loader license is not a regular file: {item.name}")
                name = item.name.removeprefix(prefix)
                notices[f"licenses/loaders/{role}/{name}"] = stream.read()
    return notices
