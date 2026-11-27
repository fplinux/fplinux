# SPDX-License-Identifier: GPL-2.0-only
"""Run delivered device-data parsers outside the source checkout."""

from __future__ import annotations

import subprocess
import sys
from typing import TYPE_CHECKING
from zipfile import ZipFile

import pytest
from fplinux_cli.build.runtime import device_data_descriptor, fitted_parser, runtime_source_files
from fplinux_cli.manifests.targets import load_target

from tests import ROOT
from tests.small.device_data.test_preparation import itel_external_radio_nand
from tests.small.device_data.uniwa_fixtures import radio_nand

if TYPE_CHECKING:
    from pathlib import Path


@pytest.mark.parametrize(
    ("target", "scenario"),
    [
        ("nokia-ta1618", "fitted"),
        ("uniwa-v1000-4g", "running-nv"),
        ("itel-neo-r60-plus", "marlin2"),
    ],
)
def test_extracted_bundle_parser_prepares_selected_data_from_unrelated_cwd(
    tmp_path: Path, target: str, scenario: str
) -> None:
    config = load_target(target)
    descriptor = device_data_descriptor(target, config)
    assert descriptor is not None
    parser = descriptor["parser"]
    assert parser is not None
    archive = tmp_path / "runtime.zip"
    with ZipFile(archive, "w") as output:
        for relative, source in runtime_source_files(target, config, root=ROOT).items():
            output.write(source, relative)
        generated = fitted_parser(target, config, root=ROOT)
        if generated is not None:
            output.writestr(*generated)
    extracted = tmp_path / "extracted"
    with ZipFile(archive) as input_archive:
        input_archive.extractall(extracted)

    nand = itel_external_radio_nand(b"R" * 592896) if scenario == "marlin2" else radio_nand()
    contents = nand.raw
    if scenario == "fitted":
        current = bytes.fromhex("65fe50889101080001000000") + b"current!"
        fixed = bytes.fromhex("65fefafa9101080001000000") + b"A" * 8
        assert contents.count(current) == 1
        contents = contents.replace(current, fixed)
    raw = tmp_path / "nand.bin"
    raw.write_bytes(contents)
    peer = ROOT / "tests/host_process/workspace/fixtures/bundle-entry-parser-peer.py"
    result = subprocess.run(
        [
            sys.executable,
            "-I",
            str(peer),
            str(extracted),
            parser,
            scenario,
            str(raw),
            str(nand.page_bytes),
        ],
        cwd=tmp_path,
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )
    assert result.returncode == 0, result.stderr
