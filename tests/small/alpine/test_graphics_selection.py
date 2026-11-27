# SPDX-License-Identifier: GPL-2.0-only
"""Target package selection keeps GPU resources on GPU-capable phones."""

from __future__ import annotations

import pytest
from fplinux_cli.alpine import selection
from fplinux_cli.manifests import platforms, targets


@pytest.mark.parametrize(
    ("target", "gpu_packages"),
    [("nokia-ta1618", False), ("xiaomi-qin-1s-plus", True)],
)
def test_graphics_delivery_follows_platform_gpu_support(
    target: str, *, gpu_packages: bool
) -> None:
    """CPU and GPU platforms build GBM, but only the GPU platform delivers full Mesa."""
    config = targets.load_target(target, "default")
    platform = platforms.load_platform(config["platform"])
    base = selection.selected_base_packages(platform, config)
    applications = selection.selected_applications(config)
    bundle = selection.bundle_packages(platform, config, base)
    order = selection.aport_build_order((*base, *bundle))

    assert "fplinux-showcase" not in base
    assert "fplinux-showcase" in applications
    assert "fplinux-showcase" in bundle
    assert "fplinux-mesa-gbm" in order
    assert order.index("fplinux-mesa-gbm") < order.index("fplinux-libweston")
    assert order.index("fplinux-mesa-gbm") < order.index("fplinux-showcase")

    if gpu_packages:
        assert "fplinux-showcase-gpu" not in (*base, *applications)
        assert "fplinux-showcase-gpu" in bundle
        assert {"fplinux-mesa", "fplinux-libweston-gl"} <= set(base)
        assert order.index("fplinux-mesa-gbm") < order.index("fplinux-mesa")
        assert order.index("fplinux-mesa") < order.index("fplinux-libweston-gl")
    else:
        assert "fplinux-showcase-gpu" not in (*base, *applications, *bundle)
        assert "fplinux-mesa" not in order
        assert "fplinux-libweston-gl" not in order


@pytest.mark.parametrize(
    ("profile", "preinstalled"),
    [("default", False), ("microsd-uboot", True)],
)
def test_application_runtimes_are_bundled_and_preinstalled_on_system_card(
    profile: str, *, preinstalled: bool
) -> None:
    config = targets.load_target("nokia-ta1618", profile)
    platform = platforms.load_platform(config["platform"])
    base = selection.selected_base_packages(platform, config)
    applications = selection.selected_applications(config)
    bundle = selection.bundle_packages(platform, config, base)
    runtimes = {"fplinux-mre", "fplinux-phoneme"}

    assert runtimes.isdisjoint(base)
    assert runtimes <= set(bundle)
    assert set(applications) & runtimes == (runtimes if preinstalled else set())
