# SPDX-License-Identifier: GPL-2.0-only
"""Select archive hosts implemented by the current platform adapters."""

import pytest
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.packaging.hosts import runtime_hosts


@pytest.mark.parametrize("target", ["nokia-ta1618", "xiaomi-qin-1s-plus"])
def test_archive_hosts_follow_current_platform_adapters(target: str) -> None:
    assert runtime_hosts(load_target(target)) == ("linux", "windows")
    assert runtime_hosts(load_target(target, "microsd-uboot")) == ()
