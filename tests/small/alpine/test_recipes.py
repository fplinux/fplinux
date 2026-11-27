# SPDX-License-Identifier: GPL-2.0-only
"""Alpine recipes scenarios."""

from __future__ import annotations

import hashlib
import py_compile
import shutil
from pathlib import Path
from typing import TYPE_CHECKING
from unittest import mock

import pytest
from fplinux_cli.alpine import (
    aports as alpine_aports,
)
from fplinux_cli.alpine import (
    recipes as alpine_recipes,
)
from fplinux_cli.alpine import (
    registration as alpine_registration,
)
from fplinux_cli.alpine import (
    rootfs_state as alpine_rootfs_state,
)
from fplinux_cli.alpine import (
    selection as alpine_selection,
)

from tests import ROOT
from tests.small.alpine.fixtures import (
    alpine_source as alpine_source,  # noqa: PLC0414 -- pytest fixture export.
)

if TYPE_CHECKING:
    from tests.small.alpine.fixtures import AlpineSourceContext


class AlpineRecipesTests:
    """Protect Alpine recipes behavior with controlled temporary inputs."""

    def test_minibase_catalog_pin_invalidates_rootfs_receipt_and_preserves_apk_recipe(
        self, alpine_source: AlpineSourceContext
    ) -> None:
        """Changing the composed base misses rootfs without rebuilding unchanged APKs."""
        before = alpine_source.recipe()
        package = alpine_recipes.alpine_package_recipe(
            alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
        )
        output = alpine_source.root / "cached-rootfs"
        output.mkdir()
        (output / "rootfs.cpio").write_bytes(b"composed root filesystem\n")
        alpine_rootfs_state.write_receipt(output, before)
        sources = alpine_source.root / "sources.lock.toml"
        original = sources.read_text()
        sources.write_text(original.replace("d" * 64, "e" * 64))
        assert alpine_rootfs_state.receipt_matches(output, alpine_source.recipe())
        sources.write_text(original.replace("a" * 64, "b" * 64))
        changed = alpine_source.recipe()
        assert changed != before
        assert not alpine_rootfs_state.receipt_matches(output, changed)
        assert alpine_source.recipe() == changed
        assert package == alpine_recipes.alpine_package_recipe(
            alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
        )

    @pytest.mark.parametrize(
        ("release_id", "release_version"),
        [("abcdef012345", "1.0.0"), ("012345abcdef", "1.0.1")],
        ids=["build-id", "release-version"],
    )
    def test_release_change_recomposes_rootfs_and_preserves_package_recipe(
        self, alpine_source: AlpineSourceContext, release_id: str, release_version: str
    ) -> None:
        """Changing either image stamp misses rootfs while unchanged APK inputs stay reusable."""
        first = alpine_source.recipe(release_id="012345abcdef")
        package = alpine_recipes.alpine_package_recipe(
            alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
        )
        output = alpine_source.root / "cached-rootfs"
        output.mkdir()
        (output / "rootfs.cpio").write_bytes(b"root filesystem\n")
        alpine_rootfs_state.write_receipt(output, first)
        assert alpine_rootfs_state.receipt_matches(output, first)
        changed = alpine_source.recipe(release_id=release_id, release_version=release_version)
        assert changed != first
        assert not alpine_rootfs_state.receipt_matches(output, changed)
        assert package == alpine_recipes.alpine_package_recipe(
            alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
        )

    def test_selected_aport_bytes_change_the_rootfs_recipe(
        self, alpine_source: AlpineSourceContext
    ) -> None:
        """A selected package-source edit invalidates the shared rootfs."""
        first = alpine_source.recipe()
        alpine_source.aport.write_bytes(
            f"pkgname={alpine_source.packages[0]}\npkgrel=1\n".encode()
        )
        second = alpine_source.recipe()
        assert (first) != (second)
        assert (second) == (alpine_source.recipe())

    def test_kernel_only_builder_bytes_do_not_change_alpine_recipes(
        self, alpine_source: AlpineSourceContext
    ) -> None:
        """Kernel-only builder edits cannot invalidate the Alpine rootfs or APK slots."""
        rootfs_before = alpine_source.recipe()
        package_before = alpine_recipes.alpine_package_recipe(
            alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
        )
        alpine_source.write(
            "scripts/fplinux_cli/build/kernel/compile.py", b"kernel implementation changed\n"
        )
        assert (rootfs_before) == (alpine_source.recipe())
        assert (package_before) == (
            alpine_recipes.alpine_package_recipe(
                alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
            )
        )

    def test_aport_python_bytecode_preserves_receipt_and_package_recipe(
        self, alpine_source: AlpineSourceContext
    ) -> None:
        """Compiling a helper is unrelated; changing its source invalidates its artifacts."""
        helper = alpine_source.write("alpine/aports/fplinux-package-a/helper.py", b"VALUE = 42\n")
        rootfs_recipe = alpine_source.recipe()
        package_recipe = alpine_recipes.alpine_package_recipe(
            alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
        )
        output = alpine_source.root / "cached-rootfs"
        output.mkdir()
        (output / "rootfs.cpio").write_bytes(b"logical composition\n")
        alpine_rootfs_state.write_receipt(output, rootfs_recipe)
        assert alpine_rootfs_state.receipt_matches(output, alpine_source.recipe())

        py_compile.compile(str(helper), doraise=True)
        assert alpine_rootfs_state.receipt_matches(output, alpine_source.recipe())
        assert (package_recipe) == (
            alpine_recipes.alpine_package_recipe(
                alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
            )
        )

        helper.write_bytes(b"VALUE = 43\n")
        assert not (alpine_rootfs_state.receipt_matches(output, alpine_source.recipe()))
        assert (package_recipe) != (
            alpine_recipes.alpine_package_recipe(
                alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
            )
        )

    @pytest.mark.parametrize(
        "source",
        [
            pytest.param("alpine/aports.py", id="aport-preparation"),
            pytest.param("alpine/packages.py", id="package-preparation"),
            pytest.param("common.py", id="shared-extraction"),
            pytest.param("build/inputs.py", id="build-inputs"),
            pytest.param("build/process.py", id="build-process"),
            pytest.param("build/sources.py", id="build-sources"),
            pytest.param("environment/downloads.py", id="verified-transfer"),
            pytest.param("manifests/values.py", id="sha-validation"),
        ],
    )
    def test_alpine_preparation_changes_invalidate_rootfs_and_package_recipes(
        self, alpine_source: AlpineSourceContext, source: str
    ) -> None:
        """Build and shared extraction changes invalidate the artifacts they prepare."""
        rootfs_before = alpine_source.recipe()
        package_before = alpine_recipes.alpine_package_recipe(
            alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
        )
        output = alpine_source.root / "cached-rootfs"
        output.mkdir()
        (output / "rootfs.cpio").write_bytes(b"logical composition\n")
        alpine_rootfs_state.write_receipt(output, rootfs_before)
        assert alpine_rootfs_state.receipt_matches(output, alpine_source.recipe())
        alpine_source.write("README.md", b"unrelated documentation\n")
        assert alpine_rootfs_state.receipt_matches(output, alpine_source.recipe())
        assert package_before == alpine_recipes.alpine_package_recipe(
            alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
        )
        alpine_source.write(f"scripts/fplinux_cli/{source}", b"preparation changed\n")
        assert not alpine_rootfs_state.receipt_matches(output, alpine_source.recipe())
        assert (rootfs_before) != (alpine_source.recipe())
        assert (package_before) != (
            alpine_recipes.alpine_package_recipe(
                alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
            )
        )

    def test_build_environment_bytes_change_alpine_recipes(
        self, alpine_source: AlpineSourceContext
    ) -> None:
        """A shared deterministic-environment edit invalidates rootfs and APK slots."""
        rootfs_before = alpine_source.recipe()
        package_before = alpine_recipes.alpine_package_recipe(
            alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
        )

        alpine_source.write("scripts/fplinux_cli/build/environment.py", b"changed environment\n")

        assert (rootfs_before) != (alpine_source.recipe())
        assert (package_before) != (
            alpine_recipes.alpine_package_recipe(
                alpine_source.packages[0], "1" * 64, alpine_source.signing_key, alpine_source.root
            )
        )

    def test_declared_shared_source_is_causal_only_for_its_consumer(
        self, alpine_source: AlpineSourceContext
    ) -> None:
        """A mapped source invalidates its consumer without relabeling another APK."""
        mapping = {alpine_source.packages[0]: ("alpine/shared/shared.c",)}
        with mock.patch.object(alpine_registration, "SHARED_APORT_SOURCES", mapping):
            before = {
                name: alpine_recipes.alpine_package_recipe(
                    name, "1" * 64, alpine_source.signing_key, alpine_source.root
                )
                for name in alpine_source.packages
            }
            rootfs_before = alpine_source.recipe()
            alpine_source.shared_source.write_bytes(b"int shared = 1;\n")
            after = {
                name: alpine_recipes.alpine_package_recipe(
                    name, "1" * 64, alpine_source.signing_key, alpine_source.root
                )
                for name in alpine_source.packages
            }
            rootfs_after = alpine_source.recipe()

        assert (rootfs_before) != (rootfs_after)
        assert (before[alpine_source.packages[0]]) != (after[alpine_source.packages[0]])
        assert (before[alpine_source.packages[1]]) == (after[alpine_source.packages[1]])

    def test_aport_declared_target_source_reaches_stage_and_only_its_receipt_changes(
        self, alpine_source: AlpineSourceContext
    ) -> None:
        """A package-local checkout path is staged and binds only its consumer's APK."""
        source = alpine_source.write("targets/fixture/package-config/settings", b"first value\n")
        digest = hashlib.sha512(source.read_bytes()).hexdigest()
        alpine_source.aport.write_text(
            "pkgname=fplinux-package-a\n"
            "# fplinux-source: targets/fixture/package-config/settings\n"
            'source="settings"\n'
            f'sha512sums="\n{digest}  settings\n"\n'
        )
        before = {
            name: alpine_recipes.alpine_package_recipe(
                name, "1" * 64, alpine_source.signing_key, alpine_source.root
            )
            for name in alpine_source.packages
        }
        rootfs_before = alpine_source.recipe()
        stage = alpine_source.directory / "stage"
        alpine_aports.materialize_aport_sources("fplinux-package-a", alpine_source.root, stage)
        assert (stage / "settings").read_bytes() == b"first value\n"
        assert f"{digest}  settings\n" in (stage / "APKBUILD").read_text()

        source.write_bytes(b"changed value\n")
        after = {
            name: alpine_recipes.alpine_package_recipe(
                name, "1" * 64, alpine_source.signing_key, alpine_source.root
            )
            for name in alpine_source.packages
        }
        assert before["fplinux-package-a"] != after["fplinux-package-a"]
        assert before["fplinux-package-b"] == after["fplinux-package-b"]
        assert rootfs_before != alpine_source.recipe()
        assert (stage / "settings").read_bytes() == b"first value\n"

    def test_aport_declaration_rejects_checkout_escape(
        self, alpine_source: AlpineSourceContext
    ) -> None:
        """A package declaration cannot copy sources outside the selected checkout."""
        alpine_source.aport.write_text("pkgname=fplinux-package-a\n# fplinux-source: ../outside\n")
        with pytest.raises(SystemExit, match="Alpine project source must be a normalized"):
            alpine_selection.shared_aport_sources("fplinux-package-a", alpine_source.root)

    def test_qin_package_materializes_its_unchanged_target_configuration(
        self, tmp_path: Path
    ) -> None:
        """The real package stage receives the board's checked configuration bytes."""
        stage = tmp_path / "qin-aport"
        alpine_aports.materialize_aport_sources("fplinux-qin1splus-config", ROOT, stage)
        target = ROOT / "targets/xiaomi-qin-1s-plus/package-config"
        assert (stage / "drirc").read_bytes() == (target / "drirc").read_bytes()
        assert (stage / "alsa.conf").read_bytes() == (target / "alsa.conf").read_bytes()

    @pytest.mark.parametrize(
        ("consumer", "source_path", "header_path", "unrelated"),
        [
            pytest.param(
                "fplinux-session",
                "lib/fplinux-shared/fplinux-status-screen.c",
                "include/fplinux/fplinux-status-screen.h",
                "fplinux-showcase",
                id="status-renderer",
            ),
            pytest.param(
                "fplinux-terminal",
                "lib/fplinux-shared/fplinux-font.c",
                "include/fplinux/fplinux-font.h",
                "fplinux-showcase",
                id="psf-reader",
            ),
        ],
    )
    def test_text_renderer_changes_only_its_consumer_and_reaches_aport_stage(
        self,
        alpine_source: AlpineSourceContext,
        *,
        consumer: str,
        source_path: str,
        header_path: str,
        unrelated: str,
    ) -> None:
        """Each display's selected text implementation is causal and reaches its stage."""
        consumers = ("fplinux-session", "fplinux-terminal", "fplinux-showcase")
        packages = alpine_selection.aport_build_order(consumers)
        for name in packages:
            alpine_source.write(f"alpine/aports/{name}/APKBUILD", f"pkgname={name}\n".encode())
        for name in packages:
            for source in alpine_selection.shared_aport_sources(name, alpine_source.root):
                relative = source.relative_to(alpine_source.root)
                original = ROOT / relative
                if original.is_dir():
                    shutil.copytree(original, source, dirs_exist_ok=True)
                else:
                    alpine_source.write(relative.as_posix(), original.read_bytes())
        font_source = alpine_source.write(source_path, b"fixture original text renderer\n")
        alpine_source.write(header_path, b"fixture text interface\n")
        before = {
            name: alpine_recipes.alpine_package_recipe(
                name, "1" * 64, alpine_source.signing_key, alpine_source.root
            )
            for name in consumers
        }

        font_source.write_bytes(b"fixture changed text renderer\n")

        after = alpine_recipes.alpine_package_recipe(
            consumer, "1" * 64, alpine_source.signing_key, alpine_source.root
        )
        assert (before[consumer]) != (after)
        stage = alpine_source.root / "stages" / consumer
        alpine_aports.materialize_aport_sources(consumer, alpine_source.root, stage)
        assert (stage / Path(source_path).name).read_bytes() == b"fixture changed text renderer\n"
        assert (stage / Path(header_path).name).read_bytes() == b"fixture text interface\n"
        assert (before[unrelated]) == (
            alpine_recipes.alpine_package_recipe(
                unrelated, "1" * 64, alpine_source.signing_key, alpine_source.root
            )
        )

    @pytest.mark.parametrize(
        ("library", "filename", "consumers", "terminal_rootfs_changes"),
        [
            pytest.param(
                "fplinux-libdrm",
                "library.c",
                ("fplinux-present",),
                False,
                id="drm-source",
            ),
            pytest.param(
                "fplinux-libtsm", "APKBUILD", ("fplinux-terminal",), True, id="tsm-aport"
            ),
            pytest.param(
                "fplinux-libxkbcommon",
                "APKBUILD",
                ("fplinux-terminal",),
                True,
                id="xkbcommon-aport",
            ),
            pytest.param("fplinux-ui", "APKBUILD", ("fplinux-terminal",), True, id="ui-aport"),
            pytest.param("fplinux-font-terminus", "APKBUILD", (), False, id="psf-font-aport"),
        ],
    )
    def test_library_changes_invalidate_consumer_recipes_only(
        self,
        alpine_source: AlpineSourceContext,
        library: str,
        filename: str,
        consumers: tuple[str, ...],
        *,
        terminal_rootfs_changes: bool,
    ) -> None:
        """Library changes invalidate linked APKs; selected runtime data invalidates rootfs."""
        packages = (
            "fplinux-font-terminus",
            "fplinux-libdrm",
            "fplinux-libtsm",
            "fplinux-libxkbcommon",
            "fplinux-present",
            "fplinux-terminal",
            "fplinux-text-shaping",
            "fplinux-ui",
            "fplinux-lvgl",
            "fplinux-wayland",
            "fplinux-icons",
        )
        for name in packages:
            alpine_source.write(f"alpine/aports/{name}/APKBUILD", f"pkgname={name}\n".encode())
            for source in alpine_selection.shared_aport_sources(name, alpine_source.root):
                alpine_source.write(
                    source.relative_to(alpine_source.root).as_posix(), b"shared source\n"
                )

        before = {
            name: alpine_recipes.alpine_package_recipe(
                name, "1" * 64, alpine_source.signing_key, alpine_source.root
            )
            for name in packages
        }
        rootfs_before = alpine_source.recipe(packages=("fplinux-terminal",))
        terminal_with_font = ("fplinux-terminal", "fplinux-font-terminus")
        font_rootfs_before = alpine_source.recipe(packages=terminal_with_font)
        alpine_source.write(f"alpine/aports/{library}/{filename}", b"changed library input\n")
        for name in packages:
            after = alpine_recipes.alpine_package_recipe(
                name, "1" * 64, alpine_source.signing_key, alpine_source.root
            )
            if name in {library, *consumers}:
                assert (before[name]) != (after), name
            else:
                assert (before[name]) == (after), name
        rootfs_after = alpine_source.recipe(packages=("fplinux-terminal",))
        assert (rootfs_before != rootfs_after) == terminal_rootfs_changes
        font_rootfs_after = alpine_source.recipe(packages=terminal_with_font)
        assert (font_rootfs_before != font_rootfs_after) == (
            terminal_rootfs_changes or library == "fplinux-font-terminus"
        )

    def test_unselected_aport_is_not_causal(self, alpine_source: AlpineSourceContext) -> None:
        """Files outside the selected package set cannot invalidate its rootfs."""
        first = alpine_source.recipe()
        alpine_source.write("alpine/aports/not-production/APKBUILD", b"pkgrel=9\n")
        assert (first) == (alpine_source.recipe())

    def test_package_set_is_causal(self, alpine_source: AlpineSourceContext) -> None:
        """Removing one otherwise valid package selects a different rootfs."""
        assert (alpine_source.recipe()) != (
            alpine_source.recipe(packages=alpine_source.packages[:1])
        )

    def test_container_runtime_recipe_is_causal(self, alpine_source: AlpineSourceContext) -> None:
        """Changing the build environment invalidates the rootfs recipe."""
        assert (alpine_source.recipe("1" * 64)) != (alpine_source.recipe("2" * 64))

    def test_display_brightness_table_changes_rootfs_recipe(
        self, alpine_source: AlpineSourceContext
    ) -> None:
        """A target brightness table change selects another rootfs generation."""
        original = {"backlight": "screen-backlight", "levels": [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10]}
        changed = {"backlight": "screen-backlight", "levels": [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11]}
        assert (alpine_source.recipe()) != (alpine_source.recipe(display_brightness=original))
        assert (alpine_source.recipe(display_brightness=original)) != (
            alpine_source.recipe(display_brightness=changed)
        )

    @staticmethod
    def test_projected_brightness_recipe_matches_prune_without_projected_values(
        alpine_source: AlpineSourceContext,
    ) -> None:
        """Prune can identify the build recipe without the projected runtime values."""
        policy = {"backlight": "panel", "levels": list(range(11))}
        source_identity = "a" * 64
        built = alpine_source.recipe(
            display_brightness=policy, display_brightness_recipe=source_identity
        )
        assert built == alpine_source.recipe(display_brightness_recipe=source_identity)
        assert built != alpine_source.recipe(display_brightness_recipe="b" * 64)

    def test_package_signing_key_is_causal(self, alpine_source: AlpineSourceContext) -> None:
        """A different persistent abuild key must produce a different recipe."""
        assert (alpine_source.recipe(signing_key="d" * 64)) != (
            alpine_source.recipe(signing_key="e" * 64)
        )
