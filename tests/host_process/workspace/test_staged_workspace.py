# SPDX-License-Identifier: GPL-2.0-only
"""Execute staged Python consumers against their selected source snapshots."""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.build.bootstrap.stage import BootRecipe, load_boot_producer
from fplinux_cli.manifests import targets
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.workspace import build_inputs as workspace_module
from fplinux_cli.workspace import capture as workspace_capture
from fplinux_cli.workspace import staging as workspace_staging

from tests import ROOT
from tests.process import run_process

STAGED_STORAGE_PEER = (
    ROOT / "tests/host_process/workspace/fixtures/staged-storage/render_card_config.py"
)


class StagedWorkspaceTests:
    """Load staged build imports and compute recipes in real Python processes."""

    def test_qin_system_card_snapshot_renders_the_shared_partition_layout(
        self, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """The selected Qin workspace delivers the system card's genimage template."""
        cache = tmp_path / "build-data"
        inherited = tmp_path / "inherited-data"
        monkeypatch.setenv("FPLINUX_DATA_DIR", str(inherited))
        sources = workspace_module.target_build_source_files(
            "xiaomi-qin-1s-plus", "microsd-uboot", selected_data_root=cache
        )
        snapshot = workspace_capture.workspace_snapshot(sources)
        staged = workspace_staging.stage_workspace_snapshot(snapshot, selected_data_root=cache)

        result = run_process(
            [
                sys.executable,
                "-B",
                str(STAGED_STORAGE_PEER),
                "xiaomi-qin-1s-plus",
                "microsd-uboot",
            ],
            name="render the external-root card config from staged build sources",
            cwd=staged,
            env={"PYTHONPATH": str(staged / "scripts")},
            timeout=20,
            check=True,
        )

        rendered = json.loads(result.stdout)
        assert staged.is_relative_to(cache)
        assert not inherited.exists()
        assert rendered["image"] == "FPLINUX.img.xz"
        configuration = rendered["configuration"]
        assert "image FPLINUX.img {" in configuration
        for partition, expected in (
            ("boot", {'image = "FPLINUX.vfat"', "offset = 33554432", "size = 2147483648"}),
            ("root", {'image = "FPLROOT.ext4"', "offset = 2181038080", "size = 67108864"}),
        ):
            block = configuration.partition(f"partition {partition} {{")[2].partition("}")[0]
            assert expected <= {line.strip() for line in block.splitlines()}

    def test_microsd_source_snapshot_supports_build_imports_and_both_configurations(self) -> None:
        """The staged source loads the build consumer and selected/default boot policies."""
        sources = workspace_module.target_build_source_files("nokia-ta1618", "microsd-uboot")
        snapshot = workspace_capture.workspace_snapshot(sources)
        with tempfile.TemporaryDirectory() as temporary:
            staged = workspace_staging.stage_workspace_snapshot(
                snapshot, selected_data_root=Path(temporary) / "build-data"
            )
            imported = subprocess.run(
                [
                    sys.executable,
                    "-B",
                    "-c",
                    "import fplinux_cli.build.__main__; import fplinux_cli.build.storage.card",
                ],
                cwd=staged,
                env={"PYTHONPATH": str(staged / "scripts")},
                capture_output=True,
                text=True,
                check=False,
                timeout=20,
            )
            assert (imported.returncode) == (0), imported.stderr
            with mock.patch.object(common, "ROOT", staged):
                card = targets.load_target("nokia-ta1618", "microsd-uboot")
                ram = targets.load_target("nokia-ta1618")

            assert (card["linux"]["root"]["kind"]) == ("external")
            assert (ram["linux"]["root"]) == ({"kind": "initramfs"})

    def test_default_source_snapshot_supports_build_import(self) -> None:
        """An ordinary RAM build loads its consumer from only staged inputs."""
        snapshot = workspace_capture.workspace_snapshot(
            workspace_module.target_build_source_files("nokia-ta1618")
        )
        with tempfile.TemporaryDirectory() as temporary:
            staged = workspace_staging.stage_workspace_snapshot(
                snapshot, selected_data_root=Path(temporary) / "build-data"
            )
            imported = subprocess.run(
                [sys.executable, "-B", "-c", "import fplinux_cli.build.__main__"],
                cwd=staged,
                env={"PYTHONPATH": str(staged / "scripts")},
                capture_output=True,
                text=True,
                check=False,
                timeout=20,
            )
        assert (imported.returncode) == (0), imported.stderr

    @pytest.mark.parametrize("profile", [None, "microsd-uboot"], ids=["ram", "microsd"])
    def test_staged_bootstrap_reads_status_screen_inputs_for_ram_and_sd(
        self, profile: str | None
    ) -> None:
        """The staged recipe follows status renderer changes for both boot paths."""
        sources = common.load_toml(common.ROOT / "sources.lock.toml")
        target = targets.load_target("nokia-ta1618", profile)
        platform = load_platform(target["platform"])
        boot = load_boot_producer(ROOT, target["platform"])
        expected = boot.bootstrap_recipe_digest(
            BootRecipe(sources, "nokia-ta1618", target, platform), b"board panel data"
        )
        snapshot = workspace_capture.workspace_snapshot(
            workspace_module.target_build_source_files("nokia-ta1618", profile)
        )
        with tempfile.TemporaryDirectory() as temporary:
            staged = workspace_staging.stage_workspace_snapshot(
                snapshot, selected_data_root=Path(temporary) / "build-data"
            )
            command = (
                "import sys; from fplinux_cli import common; "
                "from fplinux_cli.build.bootstrap.stage import BootRecipe, load_boot_producer; "
                "from fplinux_cli.manifests.targets import load_target; "
                "from fplinux_cli.manifests.platforms import load_platform; "
                "target = load_target('nokia-ta1618', sys.argv[1] or None); "
                "platform = load_platform(target['platform']); "
                "sources = common.load_toml(common.ROOT / 'sources.lock.toml'); "
                "boot = load_boot_producer(common.ROOT, target['platform']); "
                "recipe = BootRecipe(sources, 'nokia-ta1618', target, platform); "
                "print(boot.bootstrap_recipe_digest(recipe, b'board panel data'))"
            )

            def staged_digest(command: str, profile: str | None, staged: Path) -> str:
                result = subprocess.run(
                    [sys.executable, "-B", "-c", command, profile or ""],
                    cwd=staged,
                    env={"PYTHONPATH": str(staged / "scripts")},
                    capture_output=True,
                    text=True,
                    check=False,
                    timeout=20,
                )
                assert (result.returncode) == (0), result.stdout + result.stderr
                return result.stdout.strip()

            assert (staged_digest(command, profile, staged)) == (expected)
            (staged / "unrelated.c").write_bytes(b"int unrelated;\n")
            assert (staged_digest(command, profile, staged)) == (expected)
            renderer = staged / "lib/fplinux-shared/fplinux-status-screen.c"
            renderer.write_bytes(renderer.read_bytes() + b"\n/* Changed renderer. */\n")
            assert (staged_digest(command, profile, staged)) != (expected)
