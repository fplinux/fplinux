# SPDX-License-Identifier: GPL-2.0-only
"""Parallel host-tool collection order."""

from types import SimpleNamespace
from typing import TYPE_CHECKING, cast

from fplinux_cli.quality.host_tool_scheduling import pytest_collection_modifyitems

if TYPE_CHECKING:
    import pytest


def test_scheduling_prioritizes_screen_files_and_preserves_case_order() -> None:
    """Keep complete files together, with stable ties and their original case order."""
    nodeids = [
        "tests/host_tool/test_small.py::test_a",
        "tests/host_tool/test_large.py::test_a",
        "tests/host_tool/gui/apidemo/test_apidemo_navigation.py::test_b",
        "tests/host_tool/test_large.py::test_b",
        "tests/host_tool/gui/apidemo/test_apidemo_screens.py::test_a",
        "tests/host_tool/test_small.py::test_b",
        "tests/host_tool/gui/apidemo/test_apidemo_navigation.py::test_a",
    ]
    items = cast("list[pytest.Item]", [SimpleNamespace(nodeid=nodeid) for nodeid in nodeids])

    pytest_collection_modifyitems(items)

    assert [item.nodeid for item in items] == [
        nodeids[2],
        nodeids[6],
        nodeids[4],
        nodeids[0],
        nodeids[5],
        nodeids[1],
        nodeids[3],
    ]
