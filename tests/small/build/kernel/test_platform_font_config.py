# SPDX-License-Identifier: GPL-2.0-only
"""Platform font configuration is shared by build, analysis and Kbuild receipts."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest
from fplinux_cli import common
from fplinux_cli.build.kernel.configuration import prepare_kernel_config
from fplinux_cli.build.kernel.receipts import create_plan
from fplinux_cli.manifests.kernel import kconfig_values
from fplinux_cli.quality.kernel.analysis import analysis_defconfig

if TYPE_CHECKING:
    from pathlib import Path


@pytest.mark.parametrize("build_type", ["release", "debug"])
def test_sc9820e_font_configuration_is_platform_owned_and_receipted(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, build_type: str
) -> None:
    original = (common.ROOT / "platforms/sc9820e/linux/config/defconfig").read_text()
    config = tmp_path / "defconfig"
    config.write_text(original)
    policy = tmp_path / "policy"
    policy.write_bytes(
        (common.ROOT / f"platforms/sc9820e/linux/config/{build_type}.config").read_bytes()
    )
    board = tmp_path / "targets/phone/config.fragment"
    board.parent.mkdir(parents=True)
    board.write_bytes(
        (common.ROOT / "targets/xiaomi-qin-1s-plus/linux/config/config.fragment").read_bytes()
    )
    monkeypatch.setattr(common, "ROOT", tmp_path)
    platform = {
        "linux": {"defconfig": "defconfig", "build_types": {build_type: "policy"}},
    }
    display = {"boot_font": "7x14"}
    target = {
        "build_type": build_type,
        "linux": {"config_fragment": "config.fragment"},
        "display": display,
    }

    def prepare() -> tuple[bytes, str]:
        generated, inputs = prepare_kernel_config("phone", target, platform, tmp_path / "work")
        assert inputs == (config, board, policy)
        contents = generated.read_bytes()
        assert analysis_defconfig("phone", target, platform) == contents
        recipe = create_plan(
            linux_recipe="a" * 64,
            defconfig=generated,
            defconfig_path="generated/kernel.defconfig",
            arch="arm",
            cross_compile="arm-linux-",
            commands=[["make", "Image"]],
            outputs=("Image",),
            implementation=[("build/policy", policy)],
        ).recipe
        return contents, recipe

    contents, recipe = prepare()
    values = kconfig_values(contents.decode())
    previous = kconfig_values(
        original.replace("CONFIG_FONTS=y\nCONFIG_FONT_7x14=y\n", "")
        + board.read_text()
        + policy.read_text()
    )
    previous.update({"CONFIG_FONTS": "y", "CONFIG_FONT_7x14": "y"})
    assert values == previous
    assert values["CONFIG_FONTS"] == "y"
    assert values["CONFIG_FONT_7x14"] == "y"
    assert "CONFIG_FONT_6x8" not in values

    display["boot_font"] = "6x8"
    assert prepare() == (contents, recipe)

    config.write_text(original.replace("CONFIG_FONT_7x14=y", "# CONFIG_FONT_7x14 is not set"))
    changed_contents, changed_recipe = prepare()
    assert kconfig_values(changed_contents.decode())["CONFIG_FONT_7x14"] == "n"
    assert changed_recipe != recipe
