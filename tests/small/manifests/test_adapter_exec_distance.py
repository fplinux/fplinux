# SPDX-License-Identifier: GPL-2.0-only
"""UMS9117 loader execution distance defaults and validation."""

from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.manifests import targets


@pytest.mark.parametrize(("value", "expected"), [(None, 0), (0, 0), (0x314D, 0x314D)])
def test_ums_adapter_projects_exec_distance(value: int | None, expected: int) -> None:
    raw = common.load_toml(common.ROOT / "targets/nokia-ta1618/target.toml")
    if value is None:
        del raw["adapter"]["exec_distance"]
    else:
        raw["adapter"]["exec_distance"] = value
    with mock.patch.object(targets, "load_toml", return_value=raw):
        selected = targets.load_target("nokia-ta1618")
    assert selected["runtime"]["adapter"]["exec_distance"] == expected


@pytest.mark.parametrize("value", [-1, 0x10000, True])
def test_ums_adapter_rejects_invalid_exec_distance(value: object) -> None:
    raw = common.load_toml(common.ROOT / "targets/nokia-ta1618/target.toml")
    raw["adapter"]["exec_distance"] = value
    with (
        mock.patch.object(targets, "load_toml", return_value=raw),
        pytest.raises(SystemExit, match="target adapter exec_distance"),
    ):
        targets.load_target("nokia-ta1618")
