# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic transport adapter for publication and admission tests."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any, NoReturn

if TYPE_CHECKING:
    from collections.abc import Iterable
    from pathlib import Path


def runtime_dependencies(groups: Iterable[str], *, fitted: bool) -> dict[str, tuple[str, ...]]:
    """Declare the synthetic adapter's empty runtime closure."""
    del groups, fitted
    return {"runtime": (), "preparation": ()}


def validate_runtime_reader(runtime: dict[str, Any]) -> None:
    """Reject readers that the synthetic adapter cannot support."""
    if runtime["nand"] is not None or runtime["emmc"] is not None:
        message = "synthetic adapter has no phone-data reader"
        raise SystemExit(message)


def run(bundle: Path, runtime: dict[str, Any], session: object) -> NoReturn:
    """Prevent transport operations in publication tests."""
    del bundle, runtime, session
    message = "publication tests must not start a transport"
    raise AssertionError(message)
