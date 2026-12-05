# SPDX-License-Identifier: GPL-2.0-only
"""Behavior tests for the device-visible bootstrap recipe closure."""

from __future__ import annotations

import io
import json
import struct
import tarfile
from types import SimpleNamespace
from typing import TYPE_CHECKING, Any
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.build import inputs as inputs_build
from fplinux_cli.build import process as process_build
from fplinux_cli.build.bootstrap import stage as bootstrap_stage
from fplinux_cli.build.display import render_bootstrap_display, require_display_adapter
from fplinux_cli.build.storage.uboot import UbootBuild
from fplinux_cli.manifests.targets import load_target

from tests import ROOT
from tests.fdt import binary_tree

BOOTSTRAP_FILES = ROOT / "tests/small/build/bootstrap/fixtures/bootstrap-recipe"
BOOT = bootstrap_stage.load_boot_producer(ROOT, "ums9117")
PANEL_HEADER = (
    b"/* SPDX" + b'-License-Identifier: GPL-2.0-only */\n#include "fplinux-panel-data.h"\n'
)

if TYPE_CHECKING:
    from collections.abc import Callable
    from pathlib import Path


class BootstrapContext:
    """Hash only inputs copied or selected by ``build_bootstrap``."""

    def __init__(self, root: Path) -> None:
        """Create a minimal target/bootstrap projection closure."""
        self.root = root
        self.write("targets/demo/bootstrap/Makefile", b"all:\n\ttrue\n")
        self.write("targets/demo/bootstrap/main.c", b"int entry(void) { return 1; }\n")
        self.write("bootstrap/fplinux-boot-screen/screen.c", b"int screen;\n")
        self.write("include/fplinux/fplinux-status-font.h", b"font declarations\n")
        self.write("lib/fplinux/fplinux-ui-profile.json", b"profile tokens\n")
        self.write("scripts/fplinux_status_assets.py", b"asset generator\n")
        self.write("alpine/aports/fplinux-brand/generate-brand.py", b"brand generator\n")
        self.write("alpine/aports/fplinux-brand/fplinux-mark-dark.svg", b"mark\n")
        self.font_source = SimpleNamespace(id="font", algorithm="sha256", checksum="c" * 64)
        self.write("patches/vendor.patch", b"vendor patch\n")
        self.target_config = json.loads(
            (BOOTSTRAP_FILES / "target.json").read_text(encoding="utf-8")
        )
        self.target_config["platform"] = "ums9117"
        self.platform = json.loads((BOOTSTRAP_FILES / "platform.json").read_text(encoding="utf-8"))
        self.target_config["bootstrap"]["layout"] = self.platform["bootstrap"]["layout"].copy()
        self.sources = common.load_toml(BOOTSTRAP_FILES / "sources.lock.toml")
        for relative in BOOT.implementation_paths(self.target_config):
            self.write(relative, b"builder implementation\n")

    def write(self, relative: str, contents: bytes) -> Path:
        """Write one test repository file."""
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(contents)
        return path

    def digest(self, *, panel_data: bytes | None = None) -> str:
        """Compute the bootstrap recipe against the temporary repository."""
        with (
            mock.patch.object(common, "ROOT", self.root),
            mock.patch(
                "fplinux_cli.alpine.sources.aport_sources",
                return_value=[self.font_source],
            ),
        ):
            digest: str = BOOT.bootstrap_recipe_digest(
                bootstrap_stage.BootRecipe(
                    self.sources, "demo", self.target_config, self.platform
                ),
                panel_data,
            )
            return digest


@pytest.fixture
def bootstrap_context(tmp_path: Path) -> BootstrapContext:
    """Supply one owned target and bootstrap source projection."""
    return BootstrapContext(tmp_path)


def test_ram_layout_counts_only_selected_capsule_with_alignment(tmp_path: Path) -> None:
    kernel = tmp_path / "zImage"
    kernel.write_bytes(b"kernel")
    initramfs = tmp_path / "initramfs"
    initramfs.write_bytes(b"rootfs")
    stale = tmp_path / "device-data.cpio"
    stale.write_bytes(b"stale payload must not affect the reader")
    capsule = tmp_path / "selected.cpio"
    capsule.write_bytes(b"x")
    layout = {"kernel_load": 0x80000000, "kernel_size": 0x200000, "fdt_load": 0x8020000A}

    def inputs(device_data: Path | None) -> bootstrap_stage.BootstrapInputs:
        return bootstrap_stage.BootstrapInputs(
            work=tmp_path,
            zimage=kernel,
            dtb=tmp_path / "dtb",
            device_data_initramfs=device_data,
        )

    # The platform layout guard owns this size boundary before compilation.
    check_ram_payload = BOOT._check_ram_payload  # noqa: SLF001
    check_ram_payload(inputs(None), initramfs, layout)
    check_ram_payload(inputs(capsule), initramfs, layout)
    capsule.write_bytes(b"12345")
    with pytest.raises(SystemExit, match="initramfs and device data do not fit"):
        check_ram_payload(inputs(capsule), initramfs, layout)
    capsule.unlink()
    with pytest.raises(SystemExit, match=r"selected\.cpio"):
        check_ram_payload(inputs(capsule), initramfs, layout)


class BootstrapRecipeTests:
    """Hash only inputs copied or selected by ``build_bootstrap``."""

    def test_loader_display_selection_changes_the_recipe(
        self, bootstrap_context: BootstrapContext
    ) -> None:
        """Linux may retain its panel while the bootstrap switches to headless mode."""
        bootstrap_context.target_config["display"].update(width=240, height=320)
        displayed = bootstrap_context.digest()
        bootstrap_context.target_config["adapter"] = {}
        assert bootstrap_context.digest() != displayed

    @pytest.mark.parametrize(
        "changed_input",
        [
            "target-source",
            "shared-copy",
            "vendor-patch",
            "vendor-archive",
            "vendor-commit",
            "toolchain",
            "build-targets",
            "build-environment",
            "image-verifier",
            "verified-transfer",
            "sha-validation",
            "display-name",
            "record-prefix",
            "geometry",
            "image-name",
            "map-name",
            "dtb-name",
        ],
    )
    def test_bootstrap_source_shared_vendor_and_config_are_causal(
        self, bootstrap_context: BootstrapContext, changed_input: str
    ) -> None:
        """Every declared bootstrap input changes the exact recipe."""
        changes: dict[str, Callable[[], object]] = {
            "target-source": lambda: bootstrap_context.write(
                "targets/demo/bootstrap/main.c", b"int entry(void) { return 2; }\n"
            ),
            "shared-copy": lambda: bootstrap_context.write(
                "bootstrap/fplinux-boot-screen/screen.c", b"int changed_screen;\n"
            ),
            "vendor-patch": lambda: bootstrap_context.write(
                "patches/vendor.patch", b"changed vendor patch\n"
            ),
            "vendor-archive": lambda: bootstrap_context.sources["vendor"].update(
                checksum="b" * 64
            ),
            "vendor-commit": lambda: bootstrap_context.sources["vendor"].update(version="b" * 40),
            "build-targets": lambda: bootstrap_context.platform["bootstrap"].update(
                build_targets=["clean", "all"]
            ),
            "build-environment": lambda: bootstrap_context.write(
                "scripts/fplinux_cli/build/environment.py", b"changed environment\n"
            ),
            "image-verifier": lambda: bootstrap_context.write(
                "platforms/ums9117/build/verify.py", b"changed image verifier\n"
            ),
            "verified-transfer": lambda: bootstrap_context.write(
                "scripts/fplinux_cli/environment/downloads.py", b"changed verified transfer\n"
            ),
            "sha-validation": lambda: bootstrap_context.write(
                "scripts/fplinux_cli/manifests/values.py", b"changed value validation\n"
            ),
            "display-name": lambda: bootstrap_context.target_config["identity"].update(
                display_name="Demo Changed Phone"
            ),
            "record-prefix": lambda: bootstrap_context.target_config["bootstrap"].update(
                record_prefix="CHANGED"
            ),
            "geometry": lambda: bootstrap_context.target_config["display"].update(
                width=128, height=160
            ),
            "image-name": lambda: bootstrap_context.target_config["bootstrap"].update(
                image="changed.bin"
            ),
            "map-name": lambda: bootstrap_context.target_config["bootstrap"].update(
                map="obj/changed.map"
            ),
            "dtb-name": lambda: bootstrap_context.target_config["bootstrap"].update(
                dtb_destination="changed.dtb"
            ),
        }
        baseline = bootstrap_context.digest()
        if changed_input == "toolchain":
            bootstrap_context.platform["bootstrap"]["toolchain"] = "arm-none-eabi-custom"
            bootstrap_context.target_config["bootstrap"]["toolchain"] = "arm-none-eabi-custom"
        else:
            changes[changed_input]()
        assert (baseline) != (bootstrap_context.digest())

    def test_host_and_docs_are_outside_the_bootstrap_closure(
        self, bootstrap_context: BootstrapContext
    ) -> None:
        """Unselected host and documentation files must not relabel the phone image."""
        baseline = bootstrap_context.digest()
        documentation = bootstrap_context.write("docs/BUILDING.md", b"unrelated documentation\n")
        assert (baseline) == (bootstrap_context.digest())
        documentation.unlink()

        host_adapter = bootstrap_context.write(
            "platforms/demo/host/adapter.py",
            b"unrelated host adapter\n",
        )
        assert (baseline) == (bootstrap_context.digest())
        host_adapter.unlink()

        bootstrap_context.sources["vendor"]["repository"] = "https://example.invalid/other"
        assert (baseline) == (bootstrap_context.digest())
        bootstrap_context.sources["vendor"]["repository"] = "https://example.invalid/vendor"

        bootstrap_context.sources["vendor"]["url"] = "https://example.invalid/other.tar.gz"
        assert (baseline) == (bootstrap_context.digest())
        bootstrap_context.sources["vendor"]["url"] = "https://example.invalid/vendor.tar.gz"

        bootstrap_context.sources["vendor"]["license"] = "Other"
        assert (baseline) == (bootstrap_context.digest())

    def test_sd_recipe_tracks_the_shared_target_panel(
        self, bootstrap_context: BootstrapContext
    ) -> None:
        """The RAM-owned panel also invalidates its SD consumer without foreign panel inputs."""
        bootstrap_context.write("platforms/demo/bootstrap-microsd/Makefile", b"all:\n\ttrue\n")
        panel = bootstrap_context.write("targets/demo/bootstrap/lcd_config.h", b"selected panel\n")
        bootstrap_context.target_config["bootstrap"].update(
            source="platforms/demo/bootstrap-microsd", lcd_config="bootstrap/lcd_config.h"
        )
        baseline = bootstrap_context.digest()

        bootstrap_context.write("targets/another/bootstrap/lcd_config.h", b"foreign panel\n")
        assert (baseline) == (bootstrap_context.digest())
        panel.write_bytes(b"changed selected panel\n")
        assert (baseline) != (bootstrap_context.digest())

    @pytest.mark.parametrize(
        ("source", "kind"),
        [
            ("targets/demo/bootstrap", "linux"),
            ("platforms/demo/bootstrap-microsd", "uboot-stage0"),
        ],
    )
    @pytest.mark.parametrize("board_header", [False, True])
    def test_rendered_panel_data_changes_either_bootstrap_recipe(
        self, bootstrap_context: BootstrapContext, source: str, kind: str, *, board_header: bool
    ) -> None:
        """A selected LCD command change invalidates either stage without foreign inputs."""
        bootstrap_context.write("platforms/demo/bootstrap-microsd/Makefile", b"all:\n\ttrue\n")
        bootstrap_context.write("targets/demo/bootstrap/lcd_config.h", b"selected panel wrapper\n")
        bootstrap_context.target_config["display"] = load_target("nokia-ta1618")["display"]
        commands: list[dict[str, Any]] = [{"command": 0x36, "data": [0x28], "delay_ms": 0}]
        bootstrap_context.target_config["display"]["panel"]["commands"] = commands
        bootstrap_context.target_config["bootstrap"].update(
            source=source, kind=kind, lcd_config="bootstrap/lcd_config.h" if board_header else None
        )
        if kind == "uboot-stage0":
            bootstrap_context.target_config["runtime"] = load_target(
                "nokia-ta1618", "microsd-uboot"
            )["runtime"]
            adapter = ROOT / "platforms/ums9117/host/adapter.py"
            bootstrap_context.write("platforms/ums9117/host/adapter.py", adapter.read_bytes())
            bootstrap_context.write("scripts/fplinux_cli/runtime/bundle.py", b"runtime adapter\n")
        pins = {"control_base": 0xB0, "control": [[0, 0, 0x182001]]}
        panel_data = render_bootstrap_display(
            bootstrap_context.target_config["display"], platform="ums9117", pins=pins
        )
        with pytest.raises(SystemExit, match="projected from the board device tree"):
            bootstrap_context.digest()
        baseline = bootstrap_context.digest(panel_data=panel_data)
        bootstrap_context.write("platforms/demo/panels/unselected.toml", b"unselected panel\n")
        assert baseline == bootstrap_context.digest(panel_data=panel_data)

        commands[0]["data"][0] = 0x48
        changed = render_bootstrap_display(
            bootstrap_context.target_config["display"], platform="ums9117", pins=pins
        )
        assert baseline != bootstrap_context.digest(panel_data=changed)

    def test_projected_board_pins_change_bootstrap_recipe(
        self, bootstrap_context: BootstrapContext
    ) -> None:
        """A change in projected board wiring invalidates the bootstrap recipe."""
        bootstrap_context.write("targets/demo/bootstrap/lcd_config.h", b"panel wrapper\n")
        bootstrap_context.target_config["bootstrap"]["lcd_config"] = "bootstrap/lcd_config.h"

        baseline = bootstrap_context.digest(panel_data=b"panel with board pin value 1")

        assert baseline == bootstrap_context.digest(panel_data=b"panel with board pin value 1")
        assert baseline != bootstrap_context.digest(panel_data=b"panel with board pin value 2")

    @pytest.mark.parametrize(
        "source", ["targets/demo/bootstrap", "platforms/demo/bootstrap-microsd"]
    )
    def test_status_font_inputs_are_causal_for_ram_and_sd(
        self, bootstrap_context: BootstrapContext, source: str
    ) -> None:
        """A pinned font or its compile interface invalidates either bootstrap recipe."""
        bootstrap_context.write("platforms/demo/bootstrap-microsd/Makefile", b"all:\n\ttrue\n")
        bootstrap_context.target_config["bootstrap"]["source"] = source
        baseline = bootstrap_context.digest()
        bootstrap_context.sources["linux"]["url"] = "https://example.invalid/mirror.tar.xz"
        bootstrap_context.write("unrelated-font.c", b"int unrelated_font;\n")
        assert (baseline) == (bootstrap_context.digest())
        bootstrap_context.target_config["display"]["boot_font"] = "7x14"
        assert baseline == bootstrap_context.digest()
        bootstrap_context.font_source.checksum = "d" * 64
        assert baseline != bootstrap_context.digest()
        bootstrap_context.font_source.checksum = "c" * 64
        header = bootstrap_context.write(
            "include/fplinux/fplinux-status-font.h", b"changed declarations\n"
        )
        assert (baseline) != (bootstrap_context.digest())
        header.write_bytes(b"font declarations\n")
        profile = bootstrap_context.write(
            "lib/fplinux/fplinux-ui-profile.json", b"changed profile tokens\n"
        )
        assert baseline != bootstrap_context.digest()
        profile.write_bytes(b"profile tokens\n")
        bootstrap_context.write("scripts/fplinux_status_assets.py", b"changed generator\n")
        assert baseline != bootstrap_context.digest()

    def test_boot_mark_inputs_change_bootstrap_recipe(
        self, bootstrap_context: BootstrapContext
    ) -> None:
        """The selected mark follows both the generator and its artwork."""
        baseline = bootstrap_context.digest()
        generator = bootstrap_context.write(
            "alpine/aports/fplinux-brand/generate-brand.py", b"changed generator\n"
        )
        assert baseline != bootstrap_context.digest()
        generator.write_bytes(b"brand generator\n")
        bootstrap_context.write(
            "alpine/aports/fplinux-brand/fplinux-mark-dark.svg", b"changed mark\n"
        )
        assert baseline != bootstrap_context.digest()

    @pytest.mark.parametrize(
        ("source", "selected", "expected", "panel_and_kind"),
        [
            pytest.param(
                "targets/demo/bootstrap",
                "bootstrap/lcd_config.h",
                b"single selected panel\n",
                (False, "linux"),
                id="ram-panel",
            ),
            pytest.param(
                "platforms/demo/bootstrap-microsd",
                "bootstrap/lcd_config.h",
                b"single selected panel\n",
                (False, "linux"),
                id="microsd-panel",
            ),
            pytest.param(
                "targets/demo/bootstrap",
                None,
                b"complete porting table\n",
                (False, "linux"),
                id="headless-table",
            ),
            pytest.param(
                "targets/demo/bootstrap",
                None,
                PANEL_HEADER,
                (True, "linux"),
                id="ram-component-without-board-header",
            ),
            pytest.param(
                "platforms/demo/bootstrap-microsd",
                None,
                PANEL_HEADER,
                (True, "uboot-stage0"),
                id="cold-component-without-board-header",
            ),
        ],
    )
    def test_projection_selects_one_panel_or_the_headless_table(
        self,
        bootstrap_context: BootstrapContext,
        source: str,
        selected: str | None,
        expected: bytes,
        panel_and_kind: tuple[bool, str],
    ) -> None:
        """The compiler receives the target bytes for either source tree, or the full fallback."""
        component, kind = panel_and_kind
        archive = bootstrap_context.root / "cache/downloads/sources/vendor/vendor.tar.gz"
        archive.parent.mkdir(parents=True)
        with tarfile.open(archive, "w:gz") as output:
            for path, contents in (
                ("pack_reloc/Makefile", b"all:\n\ttrue\n"),
                ("runtime/lcd_config.h", b"complete porting table\n"),
            ):
                member = tarfile.TarInfo(f"vendor-{'a' * 40}/{path}")
                member.size = len(contents)
                output.addfile(member, io.BytesIO(contents))
        bootstrap_context.sources["vendor"]["checksum"] = common.sha256_file(archive)
        catalog = (BOOTSTRAP_FILES / "sources.lock.toml").read_text(encoding="utf-8")
        catalog = catalog.replace("a" * 64, common.sha256_file(archive))
        bootstrap_context.write("sources.lock.toml", catalog.encode("utf-8"))
        bootstrap_context.platform["bootstrap"]["patches"] = []
        bootstrap_context.write("targets/demo/bootstrap/lcd_config.h", b"single selected panel\n")
        bootstrap_context.write("platforms/demo/bootstrap-microsd/Makefile", b"all:\n\ttrue\n")
        zimage = bootstrap_context.write("kernel/zImage", b"kernel payload\n")
        dtb = bootstrap_context.write("kernel/target.dtb", b"device tree\n")
        root = bootstrap_context.write("rootfs/initramfs.cpio", b"RAM root\n")
        capsule = bootstrap_context.write("work/device-data.cpio", b"device data\n")
        work = bootstrap_context.root / "work"
        target = bootstrap_context.target_config
        target["bootstrap"].update(source=source, lcd_config=selected, kind=kind)
        panel_data = None
        uboot: UbootBuild | None = None
        if component:
            original = load_target(
                "nokia-110-4g", "microsd-uboot" if kind == "uboot-stage0" else None
            )
            target["display"] = original["display"]
            target["runtime"] = original["runtime"]

            def cells(*values: int) -> bytes:
                return struct.pack(f">{len(values)}I", *values)

            properties = [
                ("reg-names", b"pinmux\0pinconf\0"),
                ("reg", cells(0x402A00B0, 0x1C, 0x402A04B0, 0x1C)),
                ("sprd,pinmux-offsets", cells(0)),
                ("sprd,pinmux-values", cells(0)),
                ("sprd,pinconf-offsets", cells(0)),
                ("sprd,pinconf-values", cells(0x182001)),
            ]
            tree = binary_tree([], [("soc", [], [("display@20800000", properties, [])])])
            pins = require_display_adapter("ums9117").display_pins_from_dtb(tree)
            with pytest.raises(SystemExit, match="requires board pin data"):
                render_bootstrap_display(target["display"], platform="ums9117", pins=None)
            panel_data = render_bootstrap_display(target["display"], platform="ums9117", pins=pins)
            assert panel_data is not None
            if kind == "uboot-stage0":
                adapter = ROOT / "platforms/ums9117/host/adapter.py"
                bootstrap_context.write("platforms/ums9117/host/adapter.py", adapter.read_bytes())
                binary = bootstrap_context.write("u-boot.bin", b"second stage")
                uboot = UbootBuild(
                    binary, binary, binary, binary, binary, binary, binary, 0x83800000, {}
                )
        with (
            mock.patch.object(common, "ROOT", bootstrap_context.root),
            mock.patch.object(inputs_build, "CACHE", bootstrap_context.root / "cache"),
            # Compilation is external to this source-projection check.
            mock.patch.object(
                process_build,
                "run",
                side_effect=RuntimeError("stop before compilation"),
            ),
            pytest.raises(RuntimeError, match="stop before compilation"),
        ):
            bootstrap_stage.build_bootstrap(
                BOOT,
                bootstrap_stage.BootRecipe(
                    bootstrap_context.sources,
                    "demo",
                    bootstrap_context.target_config,
                    bootstrap_context.platform,
                ),
                bootstrap_stage.BootstrapInputs(
                    work=work,
                    zimage=zimage,
                    dtb=dtb,
                    rootfs_output=root.parent,
                    device_data_initramfs=capsule,
                    panel_data=panel_data,
                    uboot=uboot,
                ),
            )
        panel = work / "bootstrap/vendor/runtime/lcd_config.h"
        assert (panel.read_bytes()) == (expected)
        projected = panel.parent / "fplinux-panel-data.h"
        if component:
            assert projected.read_bytes() == panel_data
            assert b"0x7735, 0xffffffff," in projected.read_bytes()
            assert (
                b"#define FPLINUX_LCD_SENDER UMS9117_LCD_SENDER_SPI_8BIT" in projected.read_bytes()
            )
            assert b"{ 0x4b0, 0x00182001 }" in projected.read_bytes()
            if kind == "uboot-stage0":
                options = work / "bootstrap/bootstrap/generated/fplinux-bootstrap-options.h"
                assert b'"--lcd",\n\t"0x7735"' in options.read_bytes()
                assert b'"--spi_mode",\n\t"3"' in options.read_bytes()
        else:
            assert not projected.exists()
        font = work / "bootstrap/bootstrap/fplinux-status-font.h"
        assert font.read_bytes() == b"font declarations\n"
