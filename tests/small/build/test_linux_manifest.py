# SPDX-License-Identifier: GPL-2.0-only
"""Tests of Linux-only manifest discovery across source and platform boundaries."""

from __future__ import annotations

import tempfile
from pathlib import Path
from typing import Any

import pytest
from fplinux_cli.manifests.linux import discover_linux_targets

from tests import ROOT
from tests.fixtures import linux_inputs


@pytest.fixture
def linux_sources() -> dict[str, Any]:
    """Declare one exact archive shared by the synthetic Linux platform consumers."""
    return {
        "base": {
            "version": "test",
            "name": "linux-test.tar.xz",
            "url": "https://example.invalid/linux-test.tar.xz",
            "algorithm": "sha256",
            "checksum": "1" * 64,
        }
    }


class LinuxManifestTests:
    """Collect compatible source integrations without loading peer build artifacts."""

    @staticmethod
    def test_omitted_operations_match_explicit_empty_in_live_and_captured_discovery(
        tmp_path: Path, linux_sources: dict[str, Any]
    ) -> None:
        """Live discovery and captured inputs agree when optional operations are absent."""
        linux_inputs.platform(tmp_path, "demo", source_lock="base", arch="arm")
        manifest = linux_inputs.target(tmp_path, "phone", platform_name="demo")
        manifest.write_text(
            manifest.read_text(encoding="utf-8")
            .split("[[linux.copies]]")[0]
            .replace("patches = []\n", ""),
            encoding="utf-8",
        )
        omitted = discover_linux_targets(tmp_path, linux_sources, "1" * 64, platform="demo")
        captured = {
            path.relative_to(tmp_path).as_posix(): path.read_bytes()
            for path in tmp_path.rglob("*")
            if path.is_file()
        }
        manifest.write_text(
            manifest.read_text(encoding="utf-8").replace(
                "[linux]\n", "[linux]\npatches = []\ncopies = []\n"
            ),
            encoding="utf-8",
        )
        explicit = discover_linux_targets(tmp_path, linux_sources, "1" * 64, platform="demo")
        snapshot = discover_linux_targets(
            tmp_path, linux_sources, "1" * 64, platform="demo", captured=captured
        )

        assert omitted == explicit == snapshot
        assert omitted[0].config["linux"]["patches"] == []
        assert omitted[0].config["linux"]["copies"] == [
            {"source": "linux/overlay/drivers/demo/phone.c", "destination": "drivers/demo/phone.c"}
        ]

    @staticmethod
    @pytest.mark.parametrize(
        ("declaration", "speaker_vibration"),
        [("", False), ("speaker_vibration = true\n", True)],
    )
    def test_peer_audio_profile_defaults_omitted_topology_flags_to_false(
        tmp_path: Path, linux_sources: dict[str, Any], declaration: str, *, speaker_vibration: bool
    ) -> None:
        """Peer loading preserves false defaults and an explicitly declared vibration policy."""
        linux_inputs.platform(tmp_path, "demo", source_lock="base", arch="arm")
        target = linux_inputs.target(tmp_path, "phone", platform_name="demo")
        with target.open("a", encoding="utf-8") as output:
            output.write(
                '\n[audio_profile]\nfirmware = []\noutputs = ["headphones", "speaker"]\n'
                + declaration
            )

        targets = discover_linux_targets(tmp_path, linux_sources, "1" * 64, platform="demo")

        assert targets[0].config["audio_policy"] == {
            "headfree_headphones_only": False,
            "outputs": ["headphones", "speaker"],
            "speaker_from_headphones": False,
            "speaker_vibration": speaker_vibration,
        }

    @staticmethod
    @pytest.mark.parametrize("captured", [False, True], ids=["checkout", "captured"])
    def test_ums_peer_audio_profile_requires_outputs(
        tmp_path: Path, linux_sources: dict[str, Any], *, captured: bool
    ) -> None:
        """Reject incomplete UMS audio topology during peer discovery."""
        linux_inputs.platform(tmp_path, "ums9117", source_lock="base", arch="arm")
        adapter = tmp_path / "platforms/ums9117/build/linux.py"
        adapter.parent.mkdir(parents=True, exist_ok=True)
        adapter.write_bytes((ROOT / "platforms/ums9117/build/linux.py").read_bytes())
        target = linux_inputs.target(tmp_path, "phone", platform_name="ums9117")
        with target.open("a", encoding="utf-8") as output:
            output.write("\n[audio_profile]\nfirmware = []\n")

        snapshot = (
            {
                path.relative_to(tmp_path).as_posix(): path.read_bytes()
                for path in tmp_path.rglob("*")
                if path.is_file()
            }
            if captured
            else None
        )
        with pytest.raises(SystemExit, match="must declare outputs"):
            discover_linux_targets(
                tmp_path, linux_sources, "1" * 64, platform="ums9117", captured=snapshot
            )

    @staticmethod
    def test_qin_peer_audio_profile_does_not_require_outputs(
        tmp_path: Path, linux_sources: dict[str, Any]
    ) -> None:
        """SC9820E audio profiles retain their no-outputs declaration."""
        linux_inputs.platform(tmp_path, "sc9820e", source_lock="base", arch="arm")
        adapter = tmp_path / "platforms/sc9820e/build/linux.py"
        adapter.parent.mkdir(parents=True, exist_ok=True)
        adapter.write_bytes((ROOT / "platforms/sc9820e/build/linux.py").read_bytes())
        target = linux_inputs.target(tmp_path, "phone", platform_name="sc9820e")
        with target.open("a", encoding="utf-8") as output:
            output.write("\n[audio_profile]\nfirmware = []\n")

        targets = discover_linux_targets(tmp_path, linux_sources, "1" * 64, platform="sc9820e")

        assert targets[0].config["audio_policy"]["outputs"] == []

    @staticmethod
    def test_archive_digest_does_not_group_distinct_platforms(
        linux_sources: dict[str, Any],
    ) -> None:
        """An identical archive does not add another platform's Linux operations."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            linux_inputs.platform(root, "first", source_lock="base", arch="arm")
            linux_inputs.platform(root, "second", source_lock="alias", arch="riscv")
            linux_inputs.platform(root, "third", source_lock="different", arch="arm")
            linux_inputs.target(root, "b-phone", platform_name="second", arch="riscv")
            linux_inputs.target(root, "a-phone", platform_name="first")
            linux_inputs.target(root, "c-phone", platform_name="third")
            sources = {
                "base": linux_sources["base"],
                "alias": dict(linux_sources["base"]),
                "different": {**linux_sources["base"], "checksum": "2" * 64},
            }

            targets = discover_linux_targets(root, sources, "1" * 64, platform="first")
            (root / "platforms/second/platform.toml").unlink()
            without_foreign_platform = discover_linux_targets(
                root, sources, "1" * 64, platform="first"
            )

        assert without_foreign_platform == targets
        assert [target.name for target in targets] == ["a-phone"]
        assert targets[0].config["platform"] == "first"
        assert targets[0].platform["linux"]["arch"] == "arm"
        assert targets[0].config["identity"]["display_name"] == "Example a-phone"

    @staticmethod
    def test_linux_projection_ignores_peer_bootstrap_and_asset_requirements(
        linux_sources: dict[str, Any],
    ) -> None:
        """A peer's unbuildable loader or userspace does not hide its declared Linux inputs."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            platform = linux_inputs.platform(root, "demo", source_lock="base", arch="arm")
            target = linux_inputs.target(root, "phone", platform_name="demo")
            with platform.open("a", encoding="utf-8") as output:
                output.write(
                    '\n[bootstrap]\nsource = "absent-bootstrap"\n[rootfs]\npackages = 5\n'
                )
            with target.open("a", encoding="utf-8") as output:
                output.write("\n[adapter]\nboot_instructions = false\n[bluetooth]\nfirmware = 5\n")

            targets = discover_linux_targets(root, linux_sources, "1" * 64, platform="demo")

        assert (len(targets)) == (1)
        assert {step["destination"] for step in targets[0].config["linux"]["copies"]} == {
            "arch/arm/boot/dts/phone.dts",
            "drivers/demo/phone.c",
        }

    @staticmethod
    def test_captured_overlay_and_panel_discovery_uses_only_snapshot_inputs(
        tmp_path: Path,
        linux_sources: dict[str, Any],
    ) -> None:
        """Later checkout changes cannot alter captured operations or generated panel inputs."""
        linux_inputs.platform(tmp_path, "demo", source_lock="base", arch="arm")
        manifest = linux_inputs.target(tmp_path, "phone", platform_name="demo")
        with manifest.open("a", encoding="utf-8") as output:
            output.write(
                '\n[display]\npanel = "platforms/demo/panels/test-panel.toml"\nboot_font = "6x8"\n'
            )
        manifest.write_text(
            manifest.read_text(encoding="utf-8").replace(
                "[linux]\n",
                '[linux]\ndt_config_checks = [{path="/amplifier", '
                'compatible="example,amplifier", config="CONFIG_AMPLIFIER"}]\n',
            ),
            encoding="utf-8",
        )
        panel = tmp_path / "platforms/demo/panels/test-panel.toml"
        panel.parent.mkdir(parents=True)
        panel.write_bytes((ROOT / "tests/fixtures/display/panel.toml").read_bytes())
        adapter = linux_inputs.write(
            tmp_path,
            "platforms/demo/build/display.py",
            "def normalize_panel(raw):\n    return raw\n",
        )
        overlay = tmp_path / "targets/phone/linux/overlay"
        driver = linux_inputs.write(tmp_path, "targets/phone/linux/overlay/drivers/new.c", "old\n")
        captured = {
            path.relative_to(tmp_path).as_posix(): path.read_bytes()
            for path in tmp_path.rglob("*")
            if path.is_file()
        }
        driver.unlink()
        linux_inputs.write(tmp_path, "targets/phone/linux/overlay/drivers/later.c", "later\n")
        manifest.write_text("not TOML\n")
        panel.write_text("not TOML\n")
        adapter.write_text("not Python\n")

        discovered = discover_linux_targets(
            tmp_path, linux_sources, "1" * 64, platform="demo", captured=captured
        )

        assert discovered[0].config["display"]["width"] == 128
        assert discovered[0].config["display"]["height"] == 160
        assert discovered[0].config["linux"]["dt_config_checks"] == [
            {
                "path": "/amplifier",
                "compatible": "example,amplifier",
                "config": "CONFIG_AMPLIFIER",
            }
        ]
        assert discovered[0].config["linux"]["copies"] == [
            {"source": "linux/board.dts", "destination": "arch/arm/boot/dts/phone.dts"},
            {
                "source": "linux/overlay/drivers/demo/phone.c",
                "destination": "drivers/demo/phone.c",
            },
            {"source": "linux/overlay/drivers/new.c", "destination": "drivers/new.c"},
        ]
        assert (overlay / "drivers/later.c").is_file()

    @staticmethod
    def test_captured_peer_linux_policy_uses_captured_platform_code(
        tmp_path: Path, linux_sources: dict[str, Any]
    ) -> None:
        """A captured source keeps its platform policy after the live code changes."""
        linux_inputs.platform(tmp_path, "demo", source_lock="base", arch="arm")
        linux_inputs.target(tmp_path, "phone", platform_name="demo")
        adapter = linux_inputs.write(
            tmp_path,
            "platforms/demo/build/linux.py",
            'def peer_linux_inputs(raw, config):\n    config["platform_input"] = "captured"\n',
        )
        captured = {
            path.relative_to(tmp_path).as_posix(): path.read_bytes()
            for path in tmp_path.rglob("*")
            if path.is_file()
        }
        adapter.write_text(
            'def peer_linux_inputs(raw, config):\n    config["platform_input"] = "live"\n',
            encoding="utf-8",
        )

        (snapshot,) = discover_linux_targets(
            tmp_path, linux_sources, "1" * 64, platform="demo", captured=captured
        )
        (live,) = discover_linux_targets(tmp_path, linux_sources, "1" * 64, platform="demo")

        assert snapshot.config["platform_input"] == "captured"
        assert live.config["platform_input"] == "live"

    @staticmethod
    @pytest.mark.parametrize(
        ("selection", "chip"),
        [
            pytest.param('"declared"', "", id="missing-shared-id"),
            pytest.param(
                "0xb1a1",
                "id = 0xb1a1\nraw_page_bytes = 2176\n",
                id="duplicate-id",
            ),
            pytest.param("true", "", id="expected-id-is-not-a-flag"),
            pytest.param(
                '"declared"',
                'interface = "parallel"\nid = 0xba98\nraw_page_bytes = 1088\n'
                "page_main_bytes = 1024\noob_bytes = 64\npages_per_block = 64\n"
                "block_count = 2048\n",
                id="parallel-driver-rejects-the-property",
            ),
        ],
    )
    def test_peer_nand_projection_rejects_invalid_spi_chip_checks(
        tmp_path: Path, linux_sources: dict[str, Any], selection: str, chip: str
    ) -> None:
        """Invalid checks do not generate a device tree that makes the reader unusable."""
        linux_inputs.platform(tmp_path, "ums9117", source_lock="base", arch="arm")
        linux_inputs.write(
            tmp_path,
            "platforms/ums9117/build/linux.py",
            (ROOT / "platforms/ums9117/build/linux.py").read_text(encoding="utf-8"),
        )
        manifest = linux_inputs.target(tmp_path, "phone", platform_name="ums9117")
        declaration = manifest.read_text(encoding="utf-8").replace(
            "[linux]\n", f"[linux]\nnand_expected_id = {selection}\n"
        )
        manifest.write_text(declaration + "\n[nand]\n" + chip, encoding="utf-8")

        with pytest.raises(SystemExit, match="nand_expected_id is not supported"):
            discover_linux_targets(tmp_path, linux_sources, "1" * 64, platform="ums9117")
