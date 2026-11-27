# SPDX-License-Identifier: GPL-2.0-only
"""Target defaults preserve the concrete contracts consumed by builds and runtimes."""

from __future__ import annotations

from copy import deepcopy
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.manifests import platforms, targets


@pytest.mark.parametrize(
    ("nand", "expected"),
    [
        ({}, {"raw_device": "/dev/ums9117-nand-raw"}),
        (
            {"id": 0xB1A1, "raw_page_bytes": 2176},
            {"raw_device": "/dev/ums9117-nand-raw", "id": 0xB1A1, "raw_page_bytes": 2176},
        ),
    ],
    ids=["unknown-chip", "declared-chip"],
)
def test_target_defaults_produce_concrete_nand_and_empty_lists(
    nand: dict[str, object], expected: dict[str, object]
) -> None:
    raw = common.load_toml(common.ROOT / "targets/nokia-ta1618/target.toml")
    raw["nand"] = nand
    if not nand:
        raw["linux"].pop("nand_expected_id", None)
    explicit = deepcopy(raw)
    explicit["bundle"] = {"packages": []}
    for key in (
        "patches",
        "copies",
        "additional_forbidden_config",
        "additional_forbidden_dtb_markers",
    ):
        explicit["linux"][key] = []

    with mock.patch.object(targets, "load_toml", return_value=deepcopy(raw)):
        omitted = targets.load_target("nokia-ta1618")
    with mock.patch.object(targets, "load_toml", return_value=explicit):
        declared = targets.load_target("nokia-ta1618")

    assert omitted == declared
    assert omitted["nand"] == expected
    assert omitted["bundle"] == {"packages": []}
    assert omitted["linux"]["patches"] == []
    assert omitted["linux"]["forbidden_config"] == [
        "CONFIG_MTD=y",
        "CONFIG_UBI=y",
        "CONFIG_SCSI=y",
        "CONFIG_ATA=y",
        "CONFIG_NVME_CORE=y",
    ]
    assert omitted["linux"]["forbidden_dtb_markers"] == ["spi-nand", "mtd", "ubi", "emmc"]


def test_target_rejects_an_override_of_platform_nand_reader() -> None:
    raw = common.load_toml(common.ROOT / "targets/nokia-ta1618/target.toml")
    raw["nand"]["raw_device"] = "/dev/other"
    with (
        mock.patch.object(targets, "load_toml", return_value=raw),
        pytest.raises(SystemExit, match="raw_device is owned by the platform"),
    ):
        targets.load_target("nokia-ta1618")


def test_platform_nand_reader_requires_a_device_path() -> None:
    raw = common.load_toml(common.ROOT / "platforms/ums9117/platform.toml")
    raw["linux"]["nand_raw_device"] = "/invalid/nand.raw"
    with (
        mock.patch.object(common, "load_toml", return_value=raw),
        pytest.raises(SystemExit, match="device directly under /dev"),
    ):
        platforms.load_platform("ums9117")
