# SPDX-License-Identifier: GPL-2.0-only
"""Profile boot metadata names the actual card prefix and FIT members."""

from __future__ import annotations

from pathlib import Path

import pytest
from fplinux_cli.build.storage import stage


def test_card_profile_declares_the_boot_prefix_and_fit() -> None:
    """The card manifest protects the members that the installer actually writes."""
    config = {"image": {"kind": "ext4-root"}, "runtime": {"runnable": True}}
    files = {
        "card/boot.xz": Path("boot.xz"),
        "card/fit.itb": Path("fit.itb"),
        "card/root.ext4.xz": Path("root.ext4.xz"),
    }

    assert stage.profile_boot_artifacts(config, files) == {
        "required": ["card/boot.xz", "card/fit.itb"],
        "runnable": True,
    }


def test_card_profile_rejects_a_missing_boot_member() -> None:
    """A card bundle cannot claim boot metadata without its actual members."""
    config = {"image": {"kind": "ext4-root"}, "runtime": {"runnable": True}}

    with pytest.raises(SystemExit, match="system card boot artifact is missing"):
        stage.profile_boot_artifacts(config, {"card/boot.xz": Path("boot.xz")})


def test_ram_profile_keeps_empty_boot_requirements() -> None:
    """A RAM bundle has no profile-owned card boot members."""
    config = {"image": {"kind": "none"}, "runtime": {"runnable": True}}

    assert stage.profile_boot_artifacts(config, {}) == {
        "required": [],
        "runnable": True,
    }
