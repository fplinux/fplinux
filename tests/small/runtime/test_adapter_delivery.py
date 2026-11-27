# SPDX-License-Identifier: GPL-2.0-only
"""Runtime delivery policy for external-root builds."""

from __future__ import annotations

from typing import TYPE_CHECKING
from zipfile import ZipFile

from fplinux_cli.build.runtime import device_data_descriptor, runtime_source_files
from fplinux_cli.manifests.targets import load_target

if TYPE_CHECKING:
    from pathlib import Path


def test_external_root_archive_does_not_include_automatic_phone_data_parser(
    tmp_path: Path,
) -> None:
    """External-root runtime does not deliver the RAM-only automatic preparation parser."""
    target = "uniwa-v1000-4g"
    config = load_target(target)
    config["linux"]["root"] = {"kind": "external"}
    assert device_data_descriptor(target, config) is None
    archive = tmp_path / "runtime.zip"
    with ZipFile(archive, "w") as output:
        for relative, source in runtime_source_files(target, config).items():
            output.write(source, relative)

    with ZipFile(archive) as delivered:
        assert f"targets/{target}/uniwa_device_data.py" not in delivered.namelist()
