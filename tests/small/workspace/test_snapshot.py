# SPDX-License-Identifier: GPL-2.0-only
"""Causal immutable source snapshots before cache materialization."""

from __future__ import annotations

import subprocess
from typing import TYPE_CHECKING
from unittest import mock

import fplinux_cli.alpine.registration as alpine_registration
import fplinux_cli.workspace.build_inputs as workspace_inputs
import fplinux_cli.workspace.capture as workspace_capture
import fplinux_cli.workspace.quality_inputs as workspace_quality
import fplinux_cli.workspace.staging as workspace_staging
import pytest
from fplinux_cli import common
from fplinux_cli.build.runtime import runtime_source_files
from fplinux_cli.manifests.linux import discover_linux_targets

from tests import ROOT
from tests.fixtures import linux_inputs
from tests.small.workspace.workspace_fixtures import (
    empty_package_graph,
    workspace_root,
    write_registration_source,
    write_source,
    write_source_declarations,
)

if TYPE_CHECKING:
    from pathlib import Path
    from typing import Any


def fixture_boot_producer(*paths: str) -> mock.Mock:
    """Replace platform boot selection in tests of unrelated workspace inputs."""
    return mock.Mock(
        source_paths=mock.Mock(return_value=paths),
        source_declarations=mock.Mock(return_value=({"bootstrap", "loader_fdl1"}, [])),
    )


class WorkspaceSnapshotTests:
    """Keep cache materialization causally bound to an already read snapshot."""

    @pytest.mark.parametrize(
        "owner",
        ["environment/downloads.py", "manifests/values.py", "manifests/linux.py"],
        ids=("verified-transfer", "sha-validation", "storage-policy"),
    )
    def test_selected_build_snapshot_changes_after_a_build_owner_edit(
        self, owner: str, tmp_path: Path
    ) -> None:
        """Owner bytes are causal in the selected build; unrelated documentation is reusable."""
        captured = workspace_capture.workspace_snapshot(
            workspace_inputs.target_build_source_files("nokia-ta1618")
        )
        with workspace_root(tmp_path):
            staged = workspace_staging.stage_workspace_snapshot(captured)
        with workspace_root(staged), mock.patch.object(common, "ROOT", staged):
            before = workspace_capture.workspace_snapshot(
                workspace_inputs.target_build_source_files("nokia-ta1618")
            )
            (staged / "README.md").write_bytes(b"unrelated documentation\n")
            unrelated = workspace_capture.workspace_snapshot(
                workspace_inputs.target_build_source_files("nokia-ta1618")
            )
            assert unrelated.recipe == before.recipe
            owner_path = staged / f"scripts/fplinux_cli/{owner}"
            owner_path.write_bytes(owner_path.read_bytes() + b"\n# changed owner\n")
            changed = workspace_capture.workspace_snapshot(
                workspace_inputs.target_build_source_files("nokia-ta1618")
            )
            assert changed.recipe != before.recipe

    def test_registration_changes_follow_selected_graph_and_materialized_bytes(
        self, tmp_path: Path
    ) -> None:
        """Unselected declarations keep the build recipe; selected dependency edges miss."""
        root = tmp_path
        source = write_source(root)
        registration_name, registration_file = write_registration_source(root)
        declarations = write_source_declarations(root)
        for package in ("fplinux-selected", "fplinux-dependency", "fplinux-unrelated"):
            directory = root / "alpine/aports" / package
            directory.mkdir(parents=True)
            (directory / "APKBUILD").write_text(f"pkgname={package}\n")
        target = {
            "platform": "demo",
            "uboot": {"kind": "none"},
            "linux": {"root": {"kind": "initramfs"}},
            "device_data": {"groups": {}},
            "rootfs": {
                "base_packages": ["fplinux-selected"],
                "packages": [],
            },
            "bundle": {"packages": []},
        }
        platform: dict[str, Any] = {"rootfs": {"packages": []}, "bundle": {"packages": []}}
        dependencies: dict[str, tuple[str, ...]] = {}
        with (
            workspace_root(root),
            mock.patch.object(
                workspace_inputs, "load_boot_producer", return_value=fixture_boot_producer()
            ),
            mock.patch.object(workspace_inputs, "load_target", return_value=target),
            mock.patch.object(workspace_inputs, "load_platform", return_value=platform),
            mock.patch.object(
                workspace_inputs,
                "shared_linux_source_files",
                return_value=workspace_inputs.SharedLinuxSources(),
            ),
            mock.patch.object(
                workspace_inputs,
                "target_build_source_files",
                return_value=[
                    ("source", source),
                    (registration_name, registration_file),
                    *declarations,
                ],
            ),
            mock.patch.object(alpine_registration, "COMMON_PACKAGES", ()),
            mock.patch.object(alpine_registration, "SUBPACKAGE_APORTS", {}),
            mock.patch.object(alpine_registration, "LOCAL_BUILD_DEPENDENCIES", dependencies),
            mock.patch.object(alpine_registration, "SHARED_APORT_SOURCES", {}),
        ):
            before = workspace_inputs.target_workspace_snapshot("demo")
            first_path = workspace_staging.stage_workspace_snapshot(before)
            assert (workspace_staging.stage_workspace_snapshot(before)) == (first_path)

            dependencies["fplinux-unrelated"] = ("fplinux-dependency",)
            registration_file.write_bytes(b"# unselected dependency declaration\n")
            unrelated = workspace_inputs.target_workspace_snapshot("demo")
            assert (unrelated.recipe) == (before.recipe)
            assert (unrelated.materialization_recipe) != (before.materialization_recipe)
            second_path = workspace_staging.stage_workspace_snapshot(unrelated)
            assert (second_path) != (first_path)
            assert ((second_path / registration_name).read_bytes()) == (
                b"# unselected dependency declaration\n"
            )

            dependencies["fplinux-selected"] = ("fplinux-dependency",)
            registration_file.write_bytes(b"# selected dependency declaration\n")
            selected = workspace_inputs.target_workspace_snapshot("demo")
            assert (selected.recipe) != (unrelated.recipe)

            alpine_registration.SUBPACKAGE_APORTS.update(
                {
                    "fplinux-dependency-dev": "fplinux-dependency",
                    "fplinux-dependency-headers": "fplinux-dependency",
                }
            )
            dependencies["fplinux-selected"] = ("fplinux-dependency-dev",)
            dev = workspace_inputs.target_workspace_snapshot("demo")
            dependencies["fplinux-selected"] = ("fplinux-dependency-headers",)
            headers = workspace_inputs.target_workspace_snapshot("demo")
            assert headers.recipe != dev.recipe
            dependencies["fplinux-unrelated"] = ("fplinux-other",)
            assert workspace_inputs.target_workspace_snapshot("demo").recipe == headers.recipe

    def test_type_separates_identical_source_snapshots_and_survives_materialization(
        self, tmp_path: Path
    ) -> None:
        """Even identical fragment bytes cannot give two selected types one workspace identity."""
        root = tmp_path
        source = write_source(root)
        declarations = write_source_declarations(root)
        with (
            workspace_root(root),
            empty_package_graph(),
            mock.patch.object(
                workspace_inputs, "load_boot_producer", return_value=fixture_boot_producer()
            ),
            mock.patch.object(workspace_inputs, "load_platform", return_value={}),
            mock.patch.object(
                workspace_inputs,
                "shared_linux_source_files",
                return_value=workspace_inputs.SharedLinuxSources(),
            ),
            mock.patch.object(
                workspace_inputs,
                "target_build_source_files",
                return_value=[("source", source), write_registration_source(root), *declarations],
            ),
            mock.patch.object(
                workspace_inputs,
                "load_target",
                return_value={
                    "platform": "demo",
                    "uboot": {"kind": "none"},
                    "linux": {"root": {"kind": "initramfs"}},
                    "device_data": {"groups": {}},
                },
            ),
        ):
            release = workspace_inputs.target_workspace_snapshot("demo", build_type="release")
            debug = workspace_inputs.target_workspace_snapshot("demo", build_type="debug")
            assert (release.files) == (debug.files)
            assert (release.recipe) != (debug.recipe)
            release_path = workspace_staging.stage_workspace_snapshot(release)
            debug_path = workspace_staging.stage_workspace_snapshot(debug)
            assert (release_path) != (debug_path)
            assert ((release_path / "source").read_bytes()) == (b"source")
            assert ((debug_path / "source").read_bytes()) == (b"source")
            assert (workspace_staging.stage_workspace_snapshot(release)) == (release_path)

    def test_target_snapshot_reads_path_bytes_and_mode_without_creating_cache(
        self, tmp_path: Path
    ) -> None:
        """A target recipe is available before any workspace directory is materialized."""
        root = tmp_path
        source = write_source(root, contents=b"first", mode=0o751)
        declarations = write_source_declarations(root)
        with (
            workspace_root(root),
            empty_package_graph(),
            mock.patch.object(
                workspace_inputs, "load_boot_producer", return_value=fixture_boot_producer()
            ),
            mock.patch.object(workspace_inputs, "load_platform", return_value={}),
            mock.patch.object(
                workspace_inputs,
                "shared_linux_source_files",
                return_value=workspace_inputs.SharedLinuxSources(),
            ),
            mock.patch.object(
                workspace_inputs,
                "target_build_source_files",
                return_value=[
                    ("nested/source", source),
                    write_registration_source(root),
                    *declarations,
                ],
            ),
            mock.patch.object(
                workspace_inputs,
                "load_target",
                return_value={
                    "platform": "demo",
                    "uboot": {"kind": "none"},
                    "linux": {"root": {"kind": "initramfs"}},
                    "device_data": {"groups": {}},
                },
            ),
        ):
            snapshot = workspace_inputs.target_workspace_snapshot("demo")

        assert next(item for item in snapshot.files if item.path == "nested/source") == (
            workspace_capture.WorkspaceFile("nested/source", b"first", 0o751)
        )
        assert (len(snapshot.recipe)) == (64)
        assert not ((root / ".data").exists())

    def test_declared_target_inputs_are_causal_and_unrelated_files_are_not(
        self, tmp_path: Path
    ) -> None:
        """Declared package and source changes alter the recipe; unrelated files do not."""
        root = tmp_path

        write_registration_source(root)

        def write(relative: str, contents: bytes = b"source\n") -> Path:
            path = root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(contents)
            return path

        always = write("always.txt")
        rootfs_apkbuild = write("alpine/aports/package-a/APKBUILD")
        bundle_apkbuild = write("alpine/aports/package-b/APKBUILD")
        library_apkbuild = write("alpine/aports/package-c/APKBUILD")
        shared = write("shared/dependency.c")
        target_copy = write("targets/phone/kernel/copy.c")
        platform_patch = write("shared/platform.patch")
        bootstrap_patch = write("patches/bootstrap.patch")
        host_input = write("tools/local-input.h")
        host_patch = write("tools/local.patch")
        loader_events = write("scripts/fplinux_cli/runtime/events.py")
        panel = write("platforms/demo/panels/test-panel.toml")
        write("alpine/ramroot-init.sh", b"#!/bin/sh\nexit 0\n")
        unrelated = write("unselected.txt")

        for relative in (
            "targets/phone/target.toml",
            "targets/phone/release/manifest.toml",
            "targets/phone/kernel/config.fragment",
            "platforms/demo/kernel/defconfig",
            "platforms/demo/kernel/release.config",
            "profiles/default/profile.toml",
            "targets/phone/bootstrap/main.c",
            "targets/phone/kernel/append.cfg",
            "platforms/demo/platform.toml",
            "platforms/demo/build/boot.py",
            "platforms/demo/build/manifest.py",
            "shared/platform-copy.c",
            "shared/platform-append.cfg",
            "shared/bootstrap/main.c",
            "platforms/demo/host/adapter.py",
        ):
            write(relative)

        write_source_declarations(root, "phone")

        target: dict[str, Any] = {
            "build_type": "release",
            "platform": "demo",
            "display": {"source": "platforms/demo/panels/test-panel.toml"},
            "device_data": {"groups": {}},
            "bundle": {"packages": ["package-b"]},
            "linux": {
                "root": {"kind": "initramfs"},
                "config_fragment": "kernel/config.fragment",
                "patches": [],
                "copies": [{"source": "kernel/copy.c"}],
                "appends": [{"source": "kernel/append.cfg"}],
            },
            "bootstrap": {"backend": "ums9117", "source": "targets/phone/bootstrap"},
            "uboot": {"kind": "none"},
            "fit": {"kind": "none"},
            "image": {"kind": "none"},
            "runtime": {},
        }
        platform: dict[str, Any] = {
            "bundle": {"packages": []},
            "linux": {
                "defconfig": "platforms/demo/kernel/defconfig",
                "build_types": {"release": "platforms/demo/kernel/release.config"},
                "patches": ["shared/platform.patch"],
                "copies": [{"source": "shared/platform-copy.c"}],
                "appends": [{"source": "shared/platform-append.cfg"}],
            },
            "bootstrap": {
                "backend": "ums9117",
                "shared_copies": [{"source": "shared/bootstrap"}],
                "patches": ["patches/bootstrap.patch"],
            },
            "host": {
                "runtime_tools": {"loader": "loader"},
                "tools": [
                    {
                        "name": "loader",
                        "type": "make-archive",
                        "copies": [
                            {
                                "source": "tools/local-input.h",
                                "destination": "local-input.h",
                            }
                        ],
                        "patches": ["tools/local.patch"],
                    },
                ],
            },
        }

        adapter = "platforms/demo/host/adapter.py"
        write(
            adapter,
            b"def runtime_dependencies(groups, *, fitted):\n"
            b"    return {'runtime': (), 'preparation': ()}\n",
        )
        for source in runtime_source_files("phone", target, root=root).values():
            if source.relative_to(root).as_posix() != adapter:
                write(source.relative_to(root).as_posix())

        def shared_sources(package: str, root: Path) -> tuple[Path, ...]:
            del root
            return (shared,) if package in {"package-a", "package-b"} else ()

        with (
            workspace_root(root),
            mock.patch.object(
                workspace_inputs,
                "load_boot_producer",
                return_value=fixture_boot_producer(
                    "targets/phone/bootstrap",
                    "shared/bootstrap",
                    "patches/bootstrap.patch",
                    "platforms/demo/loader/assets.lock.toml",
                ),
            ),
            mock.patch.object(
                workspace_inputs,
                "shared_linux_source_files",
                return_value=workspace_inputs.SharedLinuxSources(),
            ),
            mock.patch.object(common, "ROOT", root),
            mock.patch.object(
                workspace_inputs,
                "STAGED_BUILD_SOURCES",
                ("always.txt", "sources.lock.toml", "alpine.lock.toml"),
            ),
            mock.patch.object(workspace_inputs, "selected_build_sources", return_value=()),
            mock.patch.object(workspace_inputs, "load_target", return_value=target),
            mock.patch.object(workspace_inputs, "load_platform", return_value=platform),
            mock.patch.object(
                workspace_inputs,
                "selected_packages",
                return_value=("package-a",),
            ),
            mock.patch.object(
                workspace_inputs,
                "bundle_packages",
                return_value=("package-b-extra",),
            ),
            mock.patch.object(
                alpine_registration,
                "SUBPACKAGE_APORTS",
                {"package-b-extra": "package-b"},
            ),
            mock.patch.object(
                alpine_registration,
                "LOCAL_BUILD_DEPENDENCIES",
                {"package-a": ("package-c",)},
            ),
            mock.patch.object(
                workspace_inputs,
                "shared_aport_sources",
                side_effect=shared_sources,
            ),
        ):
            baseline = workspace_inputs.target_workspace_snapshot("phone").recipe
            for causal in (
                always,
                rootfs_apkbuild,
                bundle_apkbuild,
                library_apkbuild,
                shared,
                target_copy,
                platform_patch,
                bootstrap_patch,
                host_input,
                host_patch,
                loader_events,
                panel,
            ):
                original = causal.read_bytes()
                causal.write_bytes(original + b"changed\n")
                assert (workspace_inputs.target_workspace_snapshot("phone").recipe) != (
                    baseline
                ), causal
                causal.write_bytes(original)

            unrelated.write_bytes(b"changed but unrelated\n")
            assert (workspace_inputs.target_workspace_snapshot("phone").recipe) == (baseline)

    def test_snapshot_recipe_includes_file_mode(self, tmp_path: Path) -> None:
        """Changing only execute permissions changes the causal recipe."""
        source = write_source(tmp_path, mode=0o644)
        first = workspace_capture.workspace_snapshot([("source", source)])
        source.chmod(0o755)
        second = workspace_capture.workspace_snapshot([("source", source)])

        assert (first.recipe) != (second.recipe)

    def test_peer_linux_edits_update_staging_without_invalidating_selected_recipe(
        self, tmp_path: Path
    ) -> None:
        """Peer C/DTS changes stay auxiliary while a shared driver remains causal."""
        root = tmp_path
        write_source_declarations(root, "phone-a")
        platform = linux_inputs.platform(root, "demo", source_lock="linux", arch="arm")
        with platform.open("a", encoding="utf-8") as output:
            output.write(
                '[bootstrap]\nbackend = "ums9117"\nvendor_source_lock = "bootstrap"\n'
                '[host.runtime_tools]\nloader = "loader"\n'
                '[[host.tools]]\nname = "loader"\ntype = "make-archive"\nsource_lock = "host"\n'
            )
        selected = linux_inputs.target(root, "phone-a", platform_name="demo")
        peer_manifest = linux_inputs.target(root, "phone-b", platform_name="demo")
        peer_manifest.write_text(
            peer_manifest.read_text(encoding="utf-8")
            .replace("patches = []", 'patches = ["linux/shared.patch"]', 1)
            .replace(
                "appends = []",
                'appends = [{source = "linux/shared.Kconfig", destination = "drivers/Kconfig"}]',
            ),
            encoding="utf-8",
        )
        with peer_manifest.open("a", encoding="utf-8") as output:
            output.write(
                '\n[display]\npanel = "platforms/demo/panels/peer.toml"\nboot_font = "6x8"\n'
            )
        peer_panel = linux_inputs.write(
            root,
            "platforms/demo/panels/peer.toml",
            (ROOT / "tests/fixtures/display/mipi-dbi-panel.toml").read_text(encoding="utf-8"),
        )
        peer_patch = linux_inputs.write(
            root,
            "targets/phone-b/linux/shared.patch",
            "--- a/drivers/shared.c\n+++ b/drivers/shared.c\n@@ -1 +1 @@\n-old\n+new\n",
        )
        peer_append = linux_inputs.write(
            root, "targets/phone-b/linux/shared.Kconfig", "config BOARD_B\n\tbool\n"
        )
        peer_overlay = linux_inputs.write(
            root,
            "targets/phone-b/linux/overlay/drivers/overlay-peer.c",
            "int overlay_peer = 1;\n",
        )
        common_driver = root / "platforms/demo/linux/overlay/drivers/demo/common.c"
        causal_sources = [
            (path.relative_to(root).as_posix(), path)
            for path in (
                root / "sources.lock.toml",
                root / "alpine.lock.toml",
                root / "platforms/demo/loader/assets.lock.toml",
                platform,
                selected,
                common_driver,
                root / "targets/phone-a/linux/overlay/drivers/demo/phone-a.c",
                root / "targets/phone-a/linux/board.dts",
            )
        ]
        causal_sources.append(write_registration_source(root))
        target_config = {
            "platform": "demo",
            "uboot": {"kind": "none"},
            "linux": {"root": {"kind": "initramfs"}},
            "bootstrap": {"backend": "ums9117"},
            "device_data": {"groups": {}},
        }
        with (
            workspace_root(root),
            empty_package_graph(),
            mock.patch.object(workspace_inputs, "load_target", return_value=target_config),
            mock.patch.object(
                workspace_inputs, "load_platform", return_value=common.load_toml(platform)
            ),
            mock.patch.object(
                workspace_inputs, "target_build_source_files", return_value=causal_sources
            ),
            mock.patch.object(
                workspace_inputs,
                "load_boot_producer",
                return_value=fixture_boot_producer(),
            ),
        ):
            before = workspace_inputs.target_workspace_snapshot("phone-a")
            before_path = workspace_staging.stage_workspace_snapshot(before)
            peer_driver = root / "targets/phone-b/linux/overlay/drivers/demo/phone-b.c"
            peer_dts = root / "targets/phone-b/linux/board.dts"
            peer_driver.write_bytes(b"changed peer driver\n")
            peer_driver.chmod(0o640)
            peer_dts.write_bytes(b"changed peer device tree\n")
            peer_overlay.write_bytes(b"int overlay_peer = 2;\n")
            peer_overlay.chmod(0o640)
            peer_panel.write_text(
                peer_panel.read_text(encoding="utf-8").replace("width = 240", "width = 241"),
                encoding="utf-8",
            )
            changed = workspace_inputs.target_workspace_snapshot("phone-a")
            changed_path = workspace_staging.stage_workspace_snapshot(changed)
            assert (before.recipe) == (changed.recipe)
            assert (before_path) != (changed_path)
            assert (
                (before_path / "targets/phone-b/linux/overlay/drivers/demo/phone-b.c").read_bytes()
            ) == (b"phone-b driver\n")
            staged_peer = changed_path / "targets/phone-b/linux/overlay/drivers/demo/phone-b.c"
            assert (staged_peer.read_bytes()) == (b"changed peer driver\n")
            assert (staged_peer.stat().st_mode & 0o777) == (0o640)
            assert ((changed_path / "targets/phone-b/linux/board.dts").read_bytes()) == (
                b"changed peer device tree\n"
            )
            staged_overlay = changed_path / "targets/phone-b/linux/overlay/drivers/overlay-peer.c"
            assert staged_overlay.read_bytes() == b"int overlay_peer = 2;\n"
            assert staged_overlay.stat().st_mode & 0o777 == 0o640
            staged_targets = discover_linux_targets(
                changed_path,
                common.load_toml(changed_path / "sources.lock.toml"),
                "1" * 64,
                platform="demo",
            )
            assert ([target.name for target in staged_targets]) == (["phone-a", "phone-b"])
            assert staged_targets[1].config["display"]["width"] == 241

            added_overlay = linux_inputs.write(
                root,
                "targets/phone-b/linux/overlay/include/new-peer.h",
                "#define NEW_PEER 1\n",
            )
            topology_change = workspace_inputs.target_workspace_snapshot("phone-a")
            assert topology_change.recipe != changed.recipe
            added_overlay.unlink()
            assert workspace_inputs.target_workspace_snapshot("phone-a").recipe == changed.recipe

            for relative in ("bootstrap/main.c", "firmware/private.bin", "rootfs/config"):
                linux_inputs.write(root, f"targets/phone-b/{relative}", "unrelated\n")
            unrelated = workspace_inputs.target_workspace_snapshot("phone-a")
            assert (changed.recipe) == (unrelated.recipe)
            assert changed.materialization_recipe != unrelated.materialization_recipe
            assert changed.release_context != unrelated.release_context
            with peer_manifest.open("a", encoding="utf-8") as output:
                output.write(
                    '\n[rootfs]\npackages = ["unrelated"]\n[bootstrap]\nsource = "missing"\n'
                )
            assert (workspace_inputs.target_workspace_snapshot("phone-a").recipe) == (
                changed.recipe
            )

            common_driver.write_bytes(b"changed shared driver\n")
            shared_change = workspace_inputs.target_workspace_snapshot("phone-a")
            assert (changed.recipe) != (shared_change.recipe)
            common_driver.write_bytes(b"common driver\n")
            for shared in (peer_patch, peer_append):
                original = shared.read_bytes()
                shared.write_bytes(original + b"changed\n")
                assert (workspace_inputs.target_workspace_snapshot("phone-a").recipe) != (
                    changed.recipe
                ), shared
                shared.write_bytes(original)
            peer_manifest.write_text(
                peer_manifest.read_text(encoding="utf-8").replace(
                    'destination = "drivers/Kconfig"', 'destination = "arch/arm/Kconfig"'
                ),
                encoding="utf-8",
            )
            redirected = workspace_inputs.target_workspace_snapshot("phone-a")
            assert (redirected.recipe) != (changed.recipe)
            peer_driver.replace(peer_driver.parent.parent / "shared.c")
            assert (workspace_inputs.target_workspace_snapshot("phone-a").recipe) != (
                redirected.recipe
            )
            workspace_staging.discard_staged_workspace_snapshot(changed, changed_path)
            assert not (changed_path.exists())
            assert before_path.is_dir()

    @staticmethod
    @pytest.mark.parametrize(
        ("relative", "ram_changes", "card_changes"),
        [
            ("alpine/ramroot-init.sh", True, False),
            ("alpine/cardroot-init.sh", False, True),
            ("alpine/card-data-directories", False, True),
            ("platforms/ums9117/bootstrap/ram/main.c", True, False),
            ("targets/nokia-ta1618/bootstrap/lcd_config.h", True, True),
            ("platforms/ums9117/bootstrap/sd-stage0/Makefile", False, True),
            ("platforms/ums9117/bootstrap/sd-stage0/sd-stage0.c", False, True),
        ],
    )
    def test_boot_input_edit_changes_only_its_profile_recipe(
        tmp_path: Path, relative: str, *, ram_changes: bool, card_changes: bool
    ) -> None:
        """Each boot input invalidates only the profile that consumes it."""
        files = dict(workspace_inputs.target_build_source_files("nokia-ta1618"))
        files.update(workspace_inputs.target_build_source_files("nokia-ta1618", "microsd-uboot"))
        snapshot = workspace_capture.workspace_snapshot(sorted(files.items()))
        with workspace_root(tmp_path):
            source = workspace_staging.stage_workspace_snapshot(snapshot)
        boot_input = source / relative
        with (
            workspace_root(source),
            mock.patch.object(common, "ROOT", source),
        ):
            before_ram = workspace_capture.workspace_snapshot(
                workspace_inputs.target_build_source_files("nokia-ta1618")
            ).recipe
            before_sd = workspace_capture.workspace_snapshot(
                workspace_inputs.target_build_source_files("nokia-ta1618", "microsd-uboot")
            ).recipe
            boot_input.write_bytes(boot_input.read_bytes() + b"\n")
            after_ram = workspace_capture.workspace_snapshot(
                workspace_inputs.target_build_source_files("nokia-ta1618")
            ).recipe
            after_sd = workspace_capture.workspace_snapshot(
                workspace_inputs.target_build_source_files("nokia-ta1618", "microsd-uboot")
            ).recipe
        assert (before_ram != after_ram) is ram_changes
        assert (before_sd != after_sd) is card_changes

    def test_snapshot_rejects_symlinked_input(self, tmp_path: Path) -> None:
        """A snapshot cannot turn a linked source into a regular staged file."""
        root = tmp_path
        source = write_source(root)
        linked = root / "linked"
        linked.symlink_to(source)

        with pytest.raises(SystemExit, match="workspace input must be a regular file"):
            workspace_capture.workspace_snapshot([("linked", linked)])

    @staticmethod
    def test_source_policy_rejects_python_cache_before_staging(tmp_path: Path) -> None:
        """Do not omit a forbidden generated artifact from the source snapshot."""
        root = tmp_path
        cache = root / "module.pyc"
        cache.write_bytes(b"generated")
        with (
            workspace_root(root),
            mock.patch(
                "fplinux_cli.workspace.quality_inputs.subprocess.run",
                return_value=subprocess.CompletedProcess(
                    ["git", "ls-files"], 0, b"module.pyc\0", b""
                ),
            ),
            pytest.raises(SystemExit, match="generated Python cache"),
        ):
            workspace_quality.quality_files(enforce_source_policy=True)
        with (
            workspace_root(root),
            mock.patch(
                "fplinux_cli.workspace.quality_inputs.subprocess.run",
                return_value=subprocess.CompletedProcess(
                    ["git", "ls-files"], 0, b"module.pyc\0", b""
                ),
            ),
        ):
            assert (workspace_quality.quality_files(enforce_source_policy=False)) == ([])

    @staticmethod
    def test_quality_inventory_reports_a_git_timeout() -> None:
        """A stuck Git inventory fails at its named boundary without staging files."""
        with (
            mock.patch(
                "fplinux_cli.workspace.quality_inputs.subprocess.run",
                side_effect=subprocess.TimeoutExpired(["git", "ls-files"], 60),
            ),
            pytest.raises(SystemExit, match="Git source inventory timed out"),
        ):
            workspace_quality.quality_files(enforce_source_policy=False)
