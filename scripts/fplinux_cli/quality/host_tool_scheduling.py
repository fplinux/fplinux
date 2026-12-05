# SPDX-License-Identifier: GPL-2.0-only
"""Order parallel host-tool files so the slowest screen workloads start early."""

from __future__ import annotations

from typing import TYPE_CHECKING

if TYPE_CHECKING:
    import pytest

_SCREEN_FILES = (
    "tests/host_tool/gui/apidemo/test_apidemo_screens.py",
    "tests/host_tool/gui/apidemo/test_apidemo_navigation.py",
)


def pytest_collection_modifyitems(items: list[pytest.Item]) -> None:
    """Keep each file's case order while scheduling expensive files first."""
    files: dict[str, list[pytest.Item]] = {}
    for item in items:
        path = item.nodeid.partition("::")[0]
        files.setdefault(path, []).append(item)

    def priority(path: str) -> tuple[int, int]:
        return (0 if path in _SCREEN_FILES else 1, -len(files[path]))

    items[:] = [item for path in sorted(files, key=priority) for item in files[path]]
