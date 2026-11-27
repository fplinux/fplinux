# SPDX-License-Identifier: GPL-2.0-only
"""Validate the CM4 firmware projection before Linux source preparation."""

import tomllib

import pytest
from fplinux_cli.build.kernel.prepare import generated_linux_files, shared_integration
from fplinux_cli.manifests import platforms, targets
from fplinux_cli.manifests.linux import discover_linux_targets
from fplinux_cli.manifests.source_catalog import resolve_source_record

from tests import ROOT


def test_cm4_firmware_projection_rejects_missing_or_ambiguous_roles() -> None:
    config = targets.load_target("nokia-ta1618")
    platform = platforms.load_platform("ums9117")
    config["device_data"]["groups"]["bluetooth"] = [
        {"source": "other-cm4.bin", "destination": "first.bin"},
        {"source": "second-cm4.bin", "destination": "second.bin"},
        {"source": "board-bt-sprd.bin", "destination": "third.bin"},
        {"source": "board-bt-rf-config.bin", "destination": "fourth.bin"},
    ]
    with pytest.raises(SystemExit, match=r"requires exactly one -cm4\.bin source"):
        generated_linux_files("nokia-ta1618", config, platform)


def test_shared_linux_projection_includes_selected_and_peer_cm4_firmware() -> None:
    platform = platforms.load_platform("ums9117")
    sources = tomllib.loads((ROOT / "sources.lock.toml").read_text(encoding="utf-8"))
    source_lock = platform["linux"]["source_lock"]
    source = resolve_source_record(source_lock, sources[source_lock])
    peers = discover_linux_targets(ROOT, sources, source.checksum, platform="ums9117")
    _, generated = shared_integration(peers)

    directory = "arch/arm/boot/dts/unisoc"
    selected = generated[f"{directory}/fplinux-nokia-ta1618-bluetooth.dtsi"]
    peer = generated[f"{directory}/fplinux-nokia-110-4g-bluetooth.dtsi"]
    assert b'"ums9117/ta1618-cm4.bin"' in selected
    assert b'"fplinux/ta1618-fm-config.bin"' in selected
    assert b'"ums9117/nokia110-cm4.bin"' in peer
    assert b'"fplinux/nokia110-fm-config.bin"' in peer
