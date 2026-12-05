# SPDX-License-Identifier: GPL-2.0-only
"""Audio policy at the independently admitted runtime-bundle boundary."""

from __future__ import annotations

import json
import shutil
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.build.runtime import adapter_dependencies
from fplinux_cli.runtime.bundle import admit_bundle

from tests import ROOT
from tests.fixtures.portable_archive import refresh_archive
from tests.windows_host_support import admitted_windows, archive_files

if TYPE_CHECKING:
    from pathlib import Path


def audio_bundle(
    root: Path,
    platform: str,
    outputs: list[str],
    *,
    group: str = "audio-profile",
    windows: bool = False,
) -> None:
    """Prepare an external bundle with a controlled physical reader and audio profile."""
    archive_files(root, platform=platform)
    if not windows:
        (root / "windows-host.json").unlink()
    manifest_path = root / "runtime-manifest.json"
    runtime = json.loads(manifest_path.read_text(encoding="utf-8"))
    runtime["device_data"] = {
        "parser": None,
        "originals_parser": "targets/demo/device_data.py" if platform == "sc9820e" else None,
        "ecc_module": None,
        "groups": {group: [{"source": "audio.bin", "destination": "audio.bin"}]},
        "required_groups": [group],
        "audio_policy": {
            "speaker_vibration": False,
            "speaker_from_headphones": False,
            "headfree_headphones_only": False,
            "outputs": outputs,
        },
        "preparation_recipe": "b" * 64,
        "fitted": False,
        "marlin2_features": None,
    }
    if platform == "ums9117":
        runtime["nand"] = {"raw_device": "/dev/raw-nand", "acquisition_recipe": "a" * 64}
    else:
        runtime["emmc"] = {
            "raw_device": "/dev/mmcblk1",
            "files": [
                {
                    "name": "audio_hw.xml",
                    "locations": [["system", "/etc/audio_hw.xml"]],
                    "max_bytes": 65536,
                }
            ],
            "acquisition_recipe": "a" * 64,
        }
        parser = root / "targets/demo/device_data.py"
        parser.parent.mkdir(parents=True, exist_ok=True)
        parser.write_text("# controlled parser\n", encoding="utf-8")
        runtime["sha256"]["targets/demo/device_data.py"] = ""
        for relative in (
            "scripts/fplinux_cli/device_data/emmc.py",
            "scripts/fplinux_cli/runtime/emmc_files.py",
            "scripts/fplinux_cli/runtime/emmc-files/collect.sh",
        ):
            destination = root / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / relative, destination)
            runtime["sha256"][relative] = ""
    config = {"platform": platform, "device_data": {"groups": runtime["device_data"]["groups"]}}
    dependencies = adapter_dependencies(config, root=ROOT, preparation=True)
    runtime["adapter_dependencies"] = [*dependencies["runtime"], *dependencies["preparation"]]
    for relative in runtime["adapter_dependencies"]:
        destination = root / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        if not destination.exists():
            shutil.copyfile(ROOT / relative, destination)
        runtime["sha256"][relative] = ""
    for relative in runtime["host_tools"].values():
        (root / relative).chmod(0o755)
    refresh_archive(root, runtime)


@pytest.mark.parametrize(
    ("platform", "outputs", "accepted"),
    [
        ("ums9117", [], False),
        ("ums9117", ["speaker"], True),
        ("sc9820e", [], True),
    ],
)
def test_admission_applies_the_selected_platform_audio_policy(
    tmp_path: Path, platform: str, outputs: list[str], *, accepted: bool
) -> None:
    audio_bundle(tmp_path, platform, outputs)
    if platform == "ums9117":
        runtime = json.loads((tmp_path / "runtime-manifest.json").read_text(encoding="utf-8"))
        assert "platforms/ums9117/build/linux.py" in runtime["sha256"]

    if not accepted:
        with pytest.raises(SystemExit, match="audio-profile outputs must not be empty"):
            admit_bundle(tmp_path)
        return
    admitted = admit_bundle(tmp_path)
    assert admitted.runtime["device_data"]["audio_policy"]["outputs"] == outputs


@pytest.mark.parametrize("card_boot", [False, True], ids=["ram", "microsd"])
def test_bundle_without_preparation_omits_audio_policy_module(
    tmp_path: Path, *, card_boot: bool
) -> None:
    archive_files(tmp_path, platform="ums9117", card_boot=card_boot)
    (tmp_path / "windows-host.json").unlink()
    runtime = json.loads((tmp_path / "runtime-manifest.json").read_text(encoding="utf-8"))
    for relative in runtime["host_tools"].values():
        (tmp_path / relative).chmod(0o755)
    refresh_archive(tmp_path, runtime)

    assert not (tmp_path / "platforms/ums9117/build/linux.py").exists()
    admitted = admit_bundle(tmp_path)
    assert admitted.runtime["device_data"] is None
    assert "platforms/ums9117/build/linux.py" not in admitted.runtime["sha256"]


def test_ram_bundle_with_other_preparation_omits_audio_policy_module(tmp_path: Path) -> None:
    audio_bundle(tmp_path, "ums9117", [], group="other-data")

    assert not (tmp_path / "platforms/ums9117/build/linux.py").exists()
    admitted = admit_bundle(tmp_path)
    assert "other-data" in admitted.runtime["device_data"]["groups"]
    assert "platforms/ums9117/build/linux.py" not in admitted.runtime["sha256"]


def test_windows_admission_checks_audio_policy_after_hashes(tmp_path: Path) -> None:
    audio_bundle(tmp_path, "ums9117", ["speaker"], windows=True)

    assert admitted_windows(tmp_path).runtime["device_data"]["audio_policy"]["outputs"] == [
        "speaker"
    ]
    policy = tmp_path / "platforms/ums9117/build/linux.py"
    with policy.open("a", encoding="utf-8") as output:
        output.write("\n# modified after publication\n")
    with pytest.raises(SystemExit, match="SHA256 mismatch"):
        admitted_windows(tmp_path)


def test_windows_admission_rejects_audio_without_outputs(tmp_path: Path) -> None:
    audio_bundle(tmp_path, "ums9117", [], windows=True)

    with pytest.raises(SystemExit, match="audio-profile outputs must not be empty"):
        admitted_windows(tmp_path)


@pytest.mark.parametrize(
    "relative",
    ["platforms/ums9117/host/adapter.py", "platforms/ums9117/build/linux.py"],
)
def test_admission_rejects_changed_platform_code_before_executing_it(
    tmp_path: Path, relative: str
) -> None:
    audio_bundle(tmp_path, "ums9117", [])
    adapter = tmp_path / relative
    marker = tmp_path / "adapter-executed"
    with adapter.open("a", encoding="utf-8") as output:
        output.write(f"\nopen({str(marker)!r}, 'w').close()\n")

    with pytest.raises(SystemExit, match="SHA256 mismatch"):
        admit_bundle(tmp_path)
    assert not marker.exists()
