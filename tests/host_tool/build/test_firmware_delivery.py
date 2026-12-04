# SPDX-License-Identifier: GPL-2.0-only
"""Build-stage firmware delivery from a selected immutable source snapshot."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from typing import TYPE_CHECKING
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.artifacts.release_identity import ReleaseContext
from fplinux_cli.build import __main__ as build_stages
from fplinux_cli.build import inputs as build_source_inputs
from fplinux_cli.build import process as build_process
from fplinux_cli.device_data.inputs import capture_phone_data
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.reporting.run import RunReporter
from fplinux_cli.workspace import build_inputs, staging

from tests.small.device_data.firmware_fixtures import (
    qin_firmware as qin_firmware,  # noqa: PLC0414 -- pytest fixture export.
)

if TYPE_CHECKING:
    from pathlib import Path

    from tests.small.device_data.firmware_fixtures import QinFirmwareContext


class RootfsBoundaryReachedError(Exception):
    """Stop before any Alpine process or later build stage can execute."""


@pytest.fixture
def firmware_workspace(qin_firmware: QinFirmwareContext, profile: str | None) -> Path:
    """Capture the real target and boot provider with controlled personal data."""
    target = load_target(qin_firmware.target, profile)
    assert target["platform"] == "sc9820e"
    target["device_data"]["groups"] = qin_firmware.groups
    release = ReleaseContext("012345abcdef", "1.0.0", None, "012345abcdef" + "0" * 52)
    data_root = qin_firmware.root / "managed"
    phone = qin_firmware.root / "data/fplinux/phones" / qin_firmware.target / "phone"
    # Admission is separate from the snapshot and build-stage delivery under test.
    prepared_firmware = capture_phone_data(qin_firmware.groups, phone)
    with mock.patch.object(build_inputs, "load_target", return_value=target):
        snapshot = build_inputs.target_workspace_snapshot(
            qin_firmware.target,
            profile,
            release_context=release,
            selected_data_root=data_root,
            prepared_firmware=prepared_firmware,
        )
        workspace = staging.stage_workspace_snapshot(snapshot, selected_data_root=data_root)
    # A later valid selection must not alter an already staged build's inputs.
    qin_firmware.publish(system_calibration=b"system calibration B\x00")
    return workspace


@pytest.mark.parametrize(
    ("profile", "root_kind"),
    [
        pytest.param(None, "initramfs", id="qin-ram-runtime-data"),
        pytest.param("microsd-uboot", "external", id="qin-system-card-rootfs"),
    ],
)
def test_build_stage_delivers_snapshot_bytes_at_the_selected_loader_boundary(
    qin_firmware: QinFirmwareContext,
    firmware_workspace: Path,
    monkeypatch: pytest.MonkeyPatch,
    profile: str | None,
    *,
    root_kind: str,
) -> None:
    """Execute configuration and snapshot recapture, stopping at Alpine execution."""
    cpio = shutil.which("cpio")
    if cpio is None:
        pytest.fail("GNU cpio is required to inspect the build-stage capsule")
    expected = {
        "wcnmodem.bin": b"radio payload\x00\x01",
        "qin1splus/system-config.bin": b"system configuration\x00",
        "qin1splus/system-cali.bin": b"system calibration A\x00",
        "qin1splus/wcn-config.bin": b"wcn configuration\x00",
        "qin1splus/wcn-cali.bin": b"wcn calibration\x00",
    }
    snapshot_firmware = firmware_workspace / (
        f".fplinux-inputs/device-data/{qin_firmware.target}/groups/wcn-firmware"
    )
    if root_kind == "external":
        captured = {
            path.relative_to(snapshot_firmware).as_posix(): path.read_bytes()
            for path in snapshot_firmware.rglob("*")
            if path.is_file()
        }
        assert captured == expected
    else:
        assert not snapshot_firmware.exists()
    current_calibration = (
        qin_firmware.root
        / "data/fplinux/phones"
        / qin_firmware.target
        / "phone/groups/wcn-firmware/system-cali.bin"
    )
    assert current_calibration.read_bytes() == b"system calibration B\x00"
    target = load_target(qin_firmware.target, profile)
    assert target["platform"] == "sc9820e"
    assert target["linux"]["root"]["kind"] == root_kind
    target["device_data"]["groups"] = qin_firmware.groups
    selected_platform = load_platform("sc9820e")
    monkeypatch.setenv("FPLINUX_ENVIRONMENT_RECIPE", "a" * 64)
    monkeypatch.setenv("FPLINUX_ENVIRONMENT_CONTENT", "b" * 64)
    # main() sets the combined image identity; keep that mutation within this case.
    monkeypatch.setenv("FPLINUX_ENVIRONMENT_ARTIFACT_RECIPE", "")
    monkeypatch.setattr(common, "ROOT", firmware_workspace)
    monkeypatch.setattr(build_source_inputs, "CACHE", qin_firmware.cache)
    monkeypatch.setattr(build_source_inputs, "OUTPUT", qin_firmware.root / "out")
    arguments = ["build-stages", "--target", qin_firmware.target, "--jobs", "1"]
    if profile is not None:
        arguments.extend(["--profile", profile])
    monkeypatch.setattr(sys, "argv", arguments)
    with (
        mock.patch.object(build_process, "lower_build_priority"),
        mock.patch.object(RunReporter, "from_environment", return_value=None),
        mock.patch.object(build_stages, "load_target", return_value=target),
        mock.patch.object(build_stages, "load_platform", return_value=selected_platform),
        mock.patch.object(build_stages, "selected_base_packages", return_value=()),
        mock.patch.object(build_stages, "bundle_packages", return_value=()),
        mock.patch.object(build_stages, "resolve_release", return_value={}),
        mock.patch.object(build_stages, "prepare_linux", return_value=(None, None)),
        mock.patch.object(
            build_stages, "build_rootfs", autospec=True, side_effect=RootfsBoundaryReachedError
        ) as rootfs,
        pytest.raises(RootfsBoundaryReachedError),
    ):
        build_stages.main()

    firmware = rootfs.call_args.kwargs["firmware"]
    delivered = {item.destination: item.contents for item in firmware}
    assert delivered == (expected if root_kind == "external" else {})
    assert len(firmware) == (5 if root_kind == "external" else 0)
    capsules = list((qin_firmware.root / "out").rglob("device-data.cpio"))
    if root_kind == "external":
        assert rootfs.call_args.kwargs["root_kind"] == "external"
        assert rootfs.call_args.kwargs["card_profile"] == "microsd-uboot"
        assert capsules == []
        return
    assert len(capsules) == 1
    assert capsules[0].stat().st_mode & 0o777 == 0o600
    extracted = qin_firmware.root / "extracted-capsule"
    extracted.mkdir()
    result = subprocess.run(
        [cpio, "--extract", "--make-directories", "--no-preserve-owner"],
        input=capsules[0].read_bytes(),
        cwd=extracted,
        env={**os.environ, "LC_ALL": "C"},
        capture_output=True,
        check=False,
        timeout=10,
    )
    assert result.returncode == 0, result.stderr.decode()
    files = {
        path.relative_to(extracted).as_posix(): path.read_bytes()
        for path in extracted.rglob("*")
        if path.is_file()
    }
    assert files == {}
    assert list(extracted.iterdir()) == []
