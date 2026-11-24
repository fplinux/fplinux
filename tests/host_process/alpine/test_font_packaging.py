# SPDX-License-Identifier: GPL-2.0-only
"""Alpine Terminus package splits use a verified source and isolated payload trees."""

from __future__ import annotations

import hashlib
import os
import shutil
import tarfile
from pathlib import Path

import pytest
from fplinux_cli.alpine.aports import materialize_aport_sources

from tests import ROOT
from tests.process import run_process

_FIXTURES = ROOT / "tests/host_process/alpine/fixtures/font-packaging"


@pytest.fixture(scope="module")
def unpacked_font_aport(tmp_path_factory: pytest.TempPathFactory) -> Path:
    """Unpack a verified license archive once for both font splits."""
    root = tmp_path_factory.mktemp("font-aport")
    checkout = root / "checkout"
    aport = checkout / "alpine/aports/fplinux-font-terminus"
    aport.mkdir(parents=True)
    shutil.copyfile(ROOT / "alpine/aports/fplinux-font-terminus/APKBUILD", aport / "APKBUILD")

    cache = root / "cache"
    original = (
        cache / "downloads/sources/aport_terminus_font_4_49_1_tar_gz/terminus-font-4.49.1.tar.gz"
    )
    original.parent.mkdir(parents=True)
    license_path = root / "OFL.TXT"
    license_path.write_bytes(b"fixture font license\n")
    with tarfile.open(original, "w:gz") as archive:
        archive.add(license_path, arcname="terminus-font-4.49.1/OFL.TXT")
    catalog = (_FIXTURES / "sources.lock.txt.in").read_text(encoding="utf-8")
    with original.open("rb") as source:
        checksum = hashlib.file_digest(source, "sha512").hexdigest()
    (checkout / "sources.lock.toml").write_text(
        catalog.replace("@CHECKSUM@", checksum), encoding="utf-8"
    )

    stage = materialize_aport_sources(
        "fplinux-font-terminus", checkout, root / "stage", cache=cache
    )
    run_process(
        ["abuild", "-F", "fetch", "verify", "unpack"],
        name="unpack verified font license original",
        timeout=30,
        cwd=stage,
        env=os.environ | {"SRCDEST": str(root / "native-sources")},
        check=True,
    )
    return stage


@pytest.mark.parametrize(
    ("cell", "filename", "other_filename"),
    [
        pytest.param("6x12", "ter-u12n.psf", "ter-u16n.psf", id="6x12-ter-u12n.psf"),
        pytest.param("8x16", "ter-u16n.psf", "ter-u12n.psf", id="8x16-ter-u16n.psf"),
    ],
)
def test_font_split_moves_selected_psf_and_copies_source_license(
    unpacked_font_aport: Path, tmp_path: Path, cell: str, filename: str, other_filename: str
) -> None:
    """Each payload uses srcdir for its license and declares an unversioned data capability."""
    apkbuild = tmp_path / "APKBUILD"
    shutil.copyfile(unpacked_font_aport / "APKBUILD", apkbuild)
    source = shutil.copytree(unpacked_font_aport / "src", tmp_path / "src")
    package = tmp_path / "package"
    child = tmp_path / "child"
    font_directory = Path("usr/share/fplinux/fonts")
    font = package / font_directory / filename
    font.parent.mkdir(parents=True)
    font.write_bytes(b"fixture selected PSF\n")
    font.chmod(0o644)
    other_font = font.parent / other_filename
    other_font.write_bytes(b"fixture other PSF\n")

    result = run_process(
        [
            "sh",
            str(_FIXTURES / "font-split.sh"),
            str(apkbuild),
            cell,
            str(source),
            str(package),
            str(child),
        ],
        name="split font payload",
        timeout=10,
        check=True,
    )

    assert result.stdout == "depends=\nprovides=fplinux-font-terminus-data\n"
    assert not font.exists()
    assert other_font.read_bytes() == b"fixture other PSF\n"
    selected_font = child / font_directory / filename
    assert selected_font.read_bytes() == b"fixture selected PSF\n"
    assert selected_font.stat().st_mode & 0o777 == 0o644
    assert set(selected_font.parent.iterdir()) == {selected_font}
    installed_license = (
        child / "usr/share/licenses" / f"fplinux-font-terminus-{cell}" / "Terminus-OFL.txt"
    )
    assert installed_license.read_bytes() == b"fixture font license\n"
    assert installed_license.stat().st_mode & 0o777 == 0o644
