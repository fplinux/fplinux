# SPDX-License-Identifier: GPL-2.0-only
"""Causal source closures and recipes for selected check scopes."""

from __future__ import annotations

import tempfile
from pathlib import Path

import pytest
from fplinux_cli.quality.inputs import check_scope_closure_digest
from fplinux_cli.quality.receipts import (
    CheckReceiptRecipe,
    check_scope_receipt_recipe,
    publish_success_receipt,
    receipt_matches,
)
from fplinux_cli.workspace.capture import WorkspaceFile, WorkspaceSnapshot

from tests import ROOT

FIXTURES = ROOT / "tests/small/quality/fixtures/check-scope"


class CheckScopeTests:
    """Keep scope recipes bound to the inputs checked by their consumers."""

    @pytest.mark.parametrize("scope", ["source", "docs", "c", "shell"])
    @pytest.mark.parametrize("module", ["markdown_links", "source_commands", "userspace_c"])
    def test_checker_implementation_change_invalidates_scope_receipt(
        self, tmp_path: Path, scope: str, module: str
    ) -> None:
        """Track checker code while preserving each scope's existing input boundary."""
        implementation = f"scripts/fplinux_cli/quality/{module}.py"
        contents = {implementation: b"original\n", "unrelated.bin": b"original\n"}

        def receipt(inputs: dict[str, bytes]) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                tuple(WorkspaceFile(path, data, 0o644) for path, data in inputs.items()),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                scope,
                check_scope_closure_digest(scope, snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        publish_success_receipt(tmp_path, receipt(contents))
        assert receipt_matches(tmp_path, receipt(contents))
        assert not receipt_matches(tmp_path, receipt({**contents, implementation: b"changed\n"}))
        assert receipt_matches(tmp_path, receipt({**contents, "unrelated.bin": b"changed\n"})) is (
            scope in {"c", "shell"}
        )

    @pytest.mark.parametrize(
        "changed_path",
        ["scripts/tool.py", "tests/fixtures/input.bin", "alpine/aports/demo/app.c", "README.md"],
    )
    def test_tests_receipt_tracks_the_complete_captured_workspace(
        self, tmp_path: Path, changed_path: str
    ) -> None:
        """The full test workload misses on captured source, fixture and mode edits."""
        contents = {
            "scripts/tool.py": b"value = 1\n",
            "tests/fixtures/input.bin": b"\x00\xff",
            "alpine/aports/demo/app.c": b"int value = 1;\n",
            "README.md": b"# Project\n",
        }

        def recipe(inputs: dict[str, bytes], *, changed_mode: bool = False) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                tuple(
                    WorkspaceFile(
                        path, data, 0o755 if changed_mode and path == changed_path else 0o644
                    )
                    for path, data in inputs.items()
                ),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                "tests",
                check_scope_closure_digest("tests", snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        publish_success_receipt(tmp_path, recipe(contents))
        assert receipt_matches(tmp_path, recipe(contents))
        changed = {**contents, changed_path: contents[changed_path] + b"changed\n"}
        assert not receipt_matches(tmp_path, recipe(changed))
        assert not receipt_matches(tmp_path, recipe(contents, changed_mode=True))
        assert not receipt_matches(tmp_path, recipe({**contents, "new-input": b"new\n"}))
        removed = contents.copy()
        del removed[changed_path]
        assert not receipt_matches(tmp_path, recipe(removed))

    def test_alpine_receipt_tracks_default_profile_without_other_profile_misses(
        self, tmp_path: Path
    ) -> None:
        """Default target validation follows its profile while unrelated profiles stay reusable."""

        def recipe(default: bytes, other: bytes) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                (
                    WorkspaceFile("profiles/default/profile.toml", default, 0o644),
                    WorkspaceFile("profiles/other/profile.toml", other, 0o644),
                    WorkspaceFile("alpine/abuild.conf", b"CFLAGS=-Os\n", 0o644),
                ),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                "alpine",
                check_scope_closure_digest("alpine", snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        original = b"[rootfs]\npackages = []\n"
        changed = b'[rootfs]\npackages = ["fplinux-invalid-profile-probe"]\n'
        first = recipe(original, original)
        publish_success_receipt(tmp_path, first)
        assert receipt_matches(tmp_path, first)
        assert receipt_matches(tmp_path, recipe(original, changed))
        second = recipe(changed, original)
        assert not receipt_matches(tmp_path, second)
        publish_success_receipt(tmp_path, second)
        assert receipt_matches(tmp_path, second)

    @pytest.mark.parametrize("owner", ["platforms/demo", "targets/demo"])
    def test_kernel_receipt_tracks_declared_overlay_contents_and_topology(
        self, tmp_path: Path, owner: str
    ) -> None:
        """New, changed and removed overlay inputs miss; unrelated source resources remain hits."""
        inputs = {
            "targets/demo/target.toml": (
                b'platform = "demo"\n[linux]\noverlay = "linux/overlay"\n'
                b"patches = []\ncopies = []\nappends = []\n"
            ),
            "platforms/demo/platform.toml": (
                b'[linux]\noverlay = "platforms/demo/linux/overlay"\n'
                b"patches = []\ncopies = []\nappends = []\n"
            ),
            f"{owner}/linux/overlay/drivers/nested/example.c": b"int example = 1;\n",
            f"{owner}/linux/notes.txt": b"unrelated\n",
        }

        def recipe(contents: dict[str, bytes]) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                tuple(WorkspaceFile(path, data, 0o644) for path, data in contents.items()),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                "kernel",
                check_scope_closure_digest("kernel", snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        publish_success_receipt(tmp_path, recipe(inputs))
        assert receipt_matches(tmp_path, recipe(inputs))
        changed = {
            **inputs,
            f"{owner}/linux/overlay/drivers/nested/example.c": b"int example = 2;\n",
        }
        assert not receipt_matches(tmp_path, recipe(changed))
        added = {**inputs, f"{owner}/linux/overlay/include/added.h": b"#define ADDED 1\n"}
        assert not receipt_matches(tmp_path, recipe(added))
        removed = inputs.copy()
        del removed[f"{owner}/linux/overlay/drivers/nested/example.c"]
        assert not receipt_matches(tmp_path, recipe(removed))
        unrelated = {**inputs, f"{owner}/linux/notes.txt": b"changed unrelated\n"}
        assert receipt_matches(tmp_path, recipe(unrelated))

    def test_kernel_receipt_tracks_selected_platform_build_code(self, tmp_path: Path) -> None:
        """A platform validator edit invalidates kernel checks, unlike an unrelated platform."""
        selected = "platforms/demo/build/board_dtb.py"
        unrelated = "platforms/other/build/board_dtb.py"
        inputs = {
            "targets/demo/target.toml": b'platform = "demo"\n',
            "platforms/demo/platform.toml": (FIXTURES / "linux-empty.toml.fixture").read_bytes(),
            selected: b"validator = 1\n",
            unrelated: b"validator = 1\n",
        }

        def recipe(contents: dict[str, bytes]) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                tuple(WorkspaceFile(path, data, 0o644) for path, data in contents.items()),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                "kernel",
                check_scope_closure_digest("kernel", snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        publish_success_receipt(tmp_path, recipe(inputs))
        assert receipt_matches(tmp_path, recipe(inputs))
        assert not receipt_matches(tmp_path, recipe({**inputs, selected: b"validator = 2\n"}))
        assert receipt_matches(tmp_path, recipe({**inputs, unrelated: b"validator = 2\n"}))

    @pytest.mark.parametrize(
        "owner",
        [
            "environment/downloads.py",
            "manifests/values.py",
            "templates.py",
            "build/machine-binding.txt.in",
        ],
        ids=("verified-transfer", "sha-validation", "template-substitution", "machine-binding"),
    )
    def test_kernel_receipt_misses_after_a_preparation_input_changes(
        self, owner: str, tmp_path: Path
    ) -> None:
        """Kernel preparation checks track source validation and generated binding inputs."""
        path = f"scripts/fplinux_cli/{owner}"
        original = (ROOT / path).read_bytes()

        def recipe(owner_bytes: bytes, documentation: bytes) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                (
                    WorkspaceFile(path, owner_bytes, 0o644),
                    WorkspaceFile("README.md", documentation, 0o644),
                ),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                "kernel",
                check_scope_closure_digest("kernel", snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        publish_success_receipt(tmp_path, recipe(original, b"documentation\n"))
        assert receipt_matches(tmp_path, recipe(original, b"documentation\n"))
        assert receipt_matches(tmp_path, recipe(original, b"changed documentation\n"))
        assert not receipt_matches(tmp_path, recipe(original + b"\n# changed owner\n", b"doc\n"))

    @pytest.mark.parametrize(
        ("scope", "changed_input", "expected_hit"),
        [
            ("kernel", "declared-panel", False),
            ("c", "declared-panel", False),
            ("kernel", "renderer", False),
            ("c", "renderer", True),
            ("kernel", "unlisted-panel", True),
            ("c", "unlisted-panel", True),
            ("kernel", "headless-panel", True),
            ("c", "headless-panel", True),
            ("kernel", "documentation", True),
            ("c", "documentation", True),
        ],
    )
    def test_panel_check_receipts_track_only_their_declared_inputs(
        self, tmp_path: Path, scope: str, changed_input: str, *, expected_hit: bool
    ) -> None:
        """Panel validation and Linux rendering revoke only their affected scope receipts."""
        inputs = {
            "targets/phone/target.toml": (
                b'platform = "demo"\n[display]\npanel = "platforms/demo/panels/chosen.toml"\n'
            ),
            "targets/headless/target.toml": (b'platform = "demo"\n[display]\nboot_font = "6x8"\n'),
            "platforms/demo/platform.toml": (FIXTURES / "linux-empty.toml.fixture").read_bytes(),
            "platforms/demo/panels/chosen.toml": b"width = 240\nheight = 320\n",
            "platforms/demo/panels/unlisted.toml": b"width = 128\nheight = 160\n",
            "platforms/demo/panels/headless.toml": b"width = 128\nheight = 160\n",
            "scripts/fplinux_cli/build/display.py": (
                FIXTURES / "render_panel.py.fixture"
            ).read_bytes(),
            "README.md": b"Phone documentation.\n",
        }
        changes = {
            "declared-panel": ("platforms/demo/panels/chosen.toml", b"width = 0\nheight = 320\n"),
            "renderer": (
                "scripts/fplinux_cli/build/display.py",
                (FIXTURES / "render_changed_panel.py.fixture").read_bytes(),
            ),
            "unlisted-panel": ("platforms/demo/panels/unlisted.toml", b"width = 0\n"),
            "headless-panel": ("platforms/demo/panels/headless.toml", b"width = 0\n"),
            "documentation": ("README.md", b"Changed phone documentation.\n"),
        }

        def recipe(contents: dict[str, bytes]) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                tuple(WorkspaceFile(path, data, 0o644) for path, data in contents.items()),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                scope,
                check_scope_closure_digest(scope, snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        publish_success_receipt(tmp_path, recipe(inputs))
        assert receipt_matches(tmp_path, recipe(inputs))
        path, changed = changes[changed_input]
        assert receipt_matches(tmp_path, recipe({**inputs, path: changed})) is expected_hit

    @pytest.mark.parametrize(
        ("scope", "original", "changed"),
        [
            (
                "alpine",
                b'COMMON_PACKAGES = ("fplinux-base",)\n',
                b'COMMON_PACKAGES = ("fplinux-base", "fplinux-cpuclock")\n',
            ),
            (
                "c",
                b'SHARED_APORT_SOURCES = {"consumer-a": ("shared.h",), "consumer-b": ()}\n',
                b'SHARED_APORT_SOURCES = {"consumer-a": (), "consumer-b": ("shared.h",)}\n',
            ),
        ],
        ids=("package-selection", "shared-source-ownership"),
    )
    def test_registration_edits_revoke_affected_check_scope_receipts(
        self, scope: str, original: bytes, changed: bytes
    ) -> None:
        """Ownership and shared-source declarations cannot reuse checks of the old inputs."""

        def receipt(scope: str, registration: bytes) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                (
                    WorkspaceFile(
                        "scripts/fplinux_cli/alpine/registration.py", registration, 0o644
                    ),
                    WorkspaceFile("alpine/aports/fplinux-base/APKBUILD", b"pkgname=base\n", 0o644),
                    WorkspaceFile("alpine/aports/consumer-a/app.c", b"int app;\n", 0o644),
                    WorkspaceFile(
                        "scripts/fplinux_cli/quality/kernel/analysis.py", b"# checker\n", 0o644
                    ),
                ),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                scope,
                check_scope_closure_digest(scope, snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        with tempfile.TemporaryDirectory() as temporary:
            cache = Path(temporary)
            publish_success_receipt(cache, receipt(scope, original))
            assert receipt_matches(cache, receipt(scope, original))
            assert not (receipt_matches(cache, receipt(scope, changed)))

    def test_kernel_receipt_tracks_only_the_selected_build_type_fragment(self) -> None:
        """Editing release policy invalidates release checks while preserving debug reuse."""
        files = (
            WorkspaceFile("targets/phone/target.toml", b'platform = "demo"\n', 0o644),
            WorkspaceFile(
                "platforms/demo/platform.toml",
                b'[linux]\noverlay = "platforms/demo/linux/overlay"\n'
                b'[linux.build_types]\nrelease = "release.config"\ndebug = "debug.config"\n',
                0o644,
            ),
            WorkspaceFile("release.config", b"CONFIG_LOG_BUF_SHIFT=16\n", 0o644),
            WorkspaceFile("debug.config", b"CONFIG_LOG_BUF_SHIFT=17\n", 0o644),
        )
        before = WorkspaceSnapshot(files, "a" * 64)
        after = WorkspaceSnapshot(
            (
                *files[:2],
                WorkspaceFile("release.config", b"CONFIG_LOG_BUF_SHIFT=15\n", 0o644),
                files[3],
            ),
            "b" * 64,
        )
        assert (check_scope_closure_digest("kernel", before)) != (
            check_scope_closure_digest("kernel", after)
        )
        assert (check_scope_closure_digest("kernel", before, build_type="debug")) == (
            check_scope_closure_digest("kernel", after, build_type="debug")
        )
        release = check_scope_receipt_recipe(
            "python", "a" * 64, environment_generation="b" * 64, orchestration_recipe="c" * 64
        )
        debug = check_scope_receipt_recipe(
            "python",
            "a" * 64,
            environment_generation="b" * 64,
            orchestration_recipe="c" * 64,
            build_type="debug",
        )
        assert (release) == (debug)

    def test_scope_receipt_misses_after_orchestration_or_generation_changes(self) -> None:
        """Do not reuse one scope across checker or image generation changes."""
        closure = "a" * 64
        orchestration = "b" * 64
        generation = "c" * 64
        first = check_scope_receipt_recipe(
            "python",
            closure,
            environment_generation=generation,
            orchestration_recipe=orchestration,
        )
        generation_changed = check_scope_receipt_recipe(
            "python", closure, environment_generation="d" * 64, orchestration_recipe=orchestration
        )
        orchestration_changed = check_scope_receipt_recipe(
            "python", closure, environment_generation=generation, orchestration_recipe="e" * 64
        )
        with tempfile.TemporaryDirectory() as temporary:
            cache = Path(temporary)
            publish_success_receipt(cache, first)
            assert receipt_matches(cache, first)
            assert not (receipt_matches(cache, generation_changed))
            assert not (receipt_matches(cache, orchestration_changed))

    def test_readme_does_not_invalidate_c_or_kernel_scope(self) -> None:
        """Keep unrelated documentation outside the two expensive closures."""
        common = (
            WorkspaceFile("README.md", b"first", 0o644),
            WorkspaceFile("alpine/aports/demo-consumer/app.c", b"int app;\n", 0o644),
            WorkspaceFile("targets/phone/kernel/board.c", b"int board;\n", 0o644),
            WorkspaceFile("scripts/fplinux_cli/quality/kernel/analysis.py", b"checker\n", 0o644),
            WorkspaceFile(
                "targets/phone/target.toml",
                b'platform = "phone"\n'
                b"[linux]\n"
                b'overlay = "linux/overlay"\n'
                b'copies = [{ source = "kernel/board.c", destination = "board.c" }]\n',
                0o644,
            ),
            WorkspaceFile(
                "platforms/phone/platform.toml",
                (FIXTURES / "linux-empty.toml.fixture").read_bytes(),
                0o644,
            ),
        )
        changed = (WorkspaceFile("README.md", b"second", 0o644), *common[1:])
        first = WorkspaceSnapshot(common, "a" * 64)
        second = WorkspaceSnapshot(changed, "b" * 64)
        assert (check_scope_closure_digest("c", first)) == (
            check_scope_closure_digest("c", second)
        )
        assert (check_scope_closure_digest("kernel", first)) == (
            check_scope_closure_digest("kernel", second)
        )
        assert (check_scope_closure_digest("source", first)) != (
            check_scope_closure_digest("source", second)
        )

        kernel_changed = WorkspaceSnapshot(
            (
                common[0],
                common[1],
                WorkspaceFile("targets/phone/kernel/board.c", b"int changed;\n", 0o644),
                common[3],
                common[4],
                common[5],
            ),
            "c" * 64,
        )
        assert (check_scope_closure_digest("c", first)) == (
            check_scope_closure_digest("c", kernel_changed)
        )
        assert (check_scope_closure_digest("kernel", first)) != (
            check_scope_closure_digest("kernel", kernel_changed)
        )

    def test_c_harness_change_updates_the_c_closure(self) -> None:
        """Treat a host C harness as a causal input to the C scope."""
        first = WorkspaceSnapshot(
            (
                WorkspaceFile(
                    "tests/host_tool/harness.c",
                    b"int main(void) { return 0; }\n",
                    0o644,
                ),
            ),
            "a" * 64,
        )
        second = WorkspaceSnapshot(
            (
                WorkspaceFile(
                    "tests/host_tool/harness.c",
                    b"int main(void) { return 1; }\n",
                    0o644,
                ),
            ),
            "b" * 64,
        )

        assert (check_scope_closure_digest("c", first)) != (
            check_scope_closure_digest("c", second)
        )

    @pytest.mark.parametrize(
        "path",
        [
            "targets/demo/kernel/target.patch",
            "targets/demo/kernel/target-copy.c",
            "targets/demo/bootstrap/referenced.h",
            "targets/demo/kernel/target-append",
            "platforms/demo/kernel/platform.patch",
            "platforms/demo/kernel/platform-copy.c",
            "platforms/demo/kernel/platform-append",
        ],
        ids=(
            "target-patch",
            "target-copy",
            "referenced-bootstrap-header",
            "target-append",
            "platform-patch",
            "platform-copy",
            "platform-append",
        ),
    )
    def test_kernel_scope_tracks_manifest_sources_without_whole_bootstrap(self, path: str) -> None:
        """Track every projected Linux input but ignore bootstrap-only sources."""
        target_manifest = (FIXTURES / "linux-target-inputs.toml.fixture").read_bytes()
        platform_manifest = (FIXTURES / "linux-platform-inputs.toml.fixture").read_bytes()
        inputs = {
            "scripts/fplinux_cli/quality/kernel/analysis.py": b"checker\n",
            "targets/demo/target.toml": target_manifest,
            "platforms/demo/platform.toml": platform_manifest,
            "targets/demo/kernel/target.patch": b"target patch\n",
            "targets/demo/kernel/target-copy.c": b"int target;\n",
            "targets/demo/bootstrap/referenced.h": b"#define DEMO 1\n",
            "targets/demo/kernel/target-append": b"obj-y += demo.o\n",
            "platforms/demo/kernel/platform.patch": b"platform patch\n",
            "platforms/demo/kernel/platform-copy.c": b"int platform;\n",
            "platforms/demo/kernel/platform-append": b"obj-y += platform.o\n",
            "targets/demo/bootstrap/main.c": b"int main;\n",
        }

        def recipe(contents: dict[str, bytes]) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                tuple(WorkspaceFile(path, data, 0o644) for path, data in contents.items()),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                "kernel",
                check_scope_closure_digest("kernel", snapshot),
                environment_generation="c" * 64,
                orchestration_recipe="d" * 64,
            )

        with tempfile.TemporaryDirectory() as temporary:
            cache = Path(temporary)
            publish_success_receipt(cache, recipe(inputs))
            changed = {**inputs, path: inputs[path] + b"changed\n"}
            assert not (receipt_matches(cache, recipe(changed)))
            bootstrap_only = {**inputs, "targets/demo/bootstrap/main.c": b"int changed;\n"}
            assert receipt_matches(cache, recipe(bootstrap_only))

    @pytest.mark.parametrize("profile", [None, "microsd-uboot"], ids=("default", "microsd-uboot"))
    def test_global_kernel_receipt_tracks_shared_and_board_configs(
        self, profile: str | None
    ) -> None:
        """Relevant config changes miss while the other boot mode remains unrelated."""
        inputs = {
            "targets/phone/target.toml": (
                b'platform = "demo"\n[linux]\noverlay = "linux/overlay"\n'
                b'config_fragment = "kernel/config.fragment"\n'
            ),
            "platforms/demo/platform.toml": (
                b'[linux]\noverlay = "platforms/demo/linux/overlay"\n'
                b'defconfig = "platforms/demo/kernel/defconfig"\n'
            ),
            "platforms/demo/kernel/defconfig": b"CONFIG_SHARED=y\n",
            "targets/phone/kernel/config.fragment": b"CONFIG_BOARD=y\n",
            "scripts/fplinux_cli/build/storage/layout.py": b'root_policy = "ram"\n',
            "profiles/default/profile.toml": b'[linux.root]\nkind = "initramfs"\n',
            "profiles/microsd-uboot/profile.toml": b'[linux.root]\nkind = "external"\n',
            "targets/phone/bootstrap/main.c": b"int bootstrap;\n",
        }

        def receipt(contents: dict[str, bytes], profile: str | None) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                tuple(WorkspaceFile(path, data, 0o644) for path, data in contents.items()),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                "kernel",
                check_scope_closure_digest("kernel", snapshot, profile=profile),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
                profile=profile,
            )

        with tempfile.TemporaryDirectory() as temporary:
            cache = Path(temporary)
            original = receipt(inputs, profile)
            publish_success_receipt(cache, original)
            assert receipt_matches(cache, receipt(inputs, profile))
            for path in (
                "platforms/demo/kernel/defconfig",
                "targets/phone/kernel/config.fragment",
                "scripts/fplinux_cli/build/storage/layout.py",
            ):
                changed = {**inputs, path: b"CONFIG_CHANGED=y\n"}
                assert not (receipt_matches(cache, receipt(changed, profile)))
            unrelated = {**inputs, "targets/phone/bootstrap/main.c": b"int changed;\n"}
            assert receipt_matches(cache, receipt(unrelated, profile))
            other_profile = "default" if profile else "microsd-uboot"
            other_changed = {
                **inputs,
                f"profiles/{other_profile}/profile.toml": b"changed\n",
            }
            assert receipt_matches(cache, receipt(other_changed, profile))
            selected_changed = {
                **inputs,
                f"profiles/{profile or 'default'}/profile.toml": b"changed\n",
            }
            assert not (receipt_matches(cache, receipt(selected_changed, profile)))

    def test_editorconfig_change_updates_metadata_closure(self) -> None:
        """Track Prettier's repository EditorConfig as metadata input."""
        first = WorkspaceSnapshot(
            (
                WorkspaceFile("scripts/fplinux_cli/quality/source.py", b"checker\n", 0o755),
                WorkspaceFile(".editorconfig", b"indent_size = 4\n", 0o644),
            ),
            "a" * 64,
        )
        second = WorkspaceSnapshot(
            (
                first.files[0],
                WorkspaceFile(".editorconfig", b"indent_size = 2\n", 0o644),
            ),
            "b" * 64,
        )
        assert (check_scope_closure_digest("metadata", first)) != (
            check_scope_closure_digest("metadata", second)
        )

    def test_executable_prettier_config_includes_local_helpers(self) -> None:
        """Imported local helpers are causal inputs to an executable Prettier config."""
        common = (
            WorkspaceFile("scripts/fplinux_cli/quality/source.py", b"checker\n", 0o755),
            WorkspaceFile("prettier.config.mjs", b'import "./helper.mjs";\n', 0o644),
        )
        first = WorkspaceSnapshot(
            (*common, WorkspaceFile("helper.mjs", b"first\n", 0o644)),
            "a" * 64,
        )
        second = WorkspaceSnapshot(
            (*common, WorkspaceFile("helper.mjs", b"second\n", 0o644)),
            "b" * 64,
        )
        assert (check_scope_closure_digest("metadata", first)) != (
            check_scope_closure_digest("metadata", second)
        )

    @pytest.mark.parametrize(
        ("changed_path", "expected_hit"),
        [
            (".prettierrc.json", False),
            ("data.json", False),
            ("site/config/prettier.config.mjs", True),
            ("site/src/components/Hero.astro", True),
            ("site/src/data/support.json", True),
            ("README.md", True),
        ],
    )
    def test_metadata_receipts_use_the_root_formatter_configuration(
        self, changed_path: str, tmp_path: Path, *, expected_hit: bool
    ) -> None:
        """Website formatting and content cannot invalidate root metadata checks."""
        contents = {
            "scripts/fplinux_cli/quality/source.py": b"checker\n",
            ".prettierrc.json": b'{"tabWidth": 2}\n',
            "data.json": b'{"title": "Original"}\n',
            "site/config/prettier.config.mjs": b"export default {};\n",
            "site/src/components/Hero.astro": b"<main/>\n",
            "site/src/data/support.json": b"{}\n",
            "README.md": b"# Project\n",
        }

        def receipt(inputs: dict[str, bytes]) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                tuple(WorkspaceFile(path, data, 0o644) for path, data in inputs.items()),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                "metadata",
                check_scope_closure_digest("metadata", snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        publish_success_receipt(tmp_path, receipt(contents))
        assert receipt_matches(tmp_path, receipt(contents))
        changed = {**contents, changed_path: contents[changed_path] + b"changed\n"}
        assert receipt_matches(tmp_path, receipt(changed)) is expected_hit

    def test_c_scope_tracks_bootstrap_and_its_quoted_header(self) -> None:
        """The header reached by a bootstrap source is causal alongside the source itself."""
        common = (
            WorkspaceFile("scripts/fplinux_cli/quality/source.py", b"checker\n", 0o755),
            WorkspaceFile(
                "targets/demo/kernel/bootstrap/start.c",
                b'#include "targets/demo/kernel/tool.h"\nint start;\n',
                0o644,
            ),
            WorkspaceFile("targets/demo/kernel/tool.h", b"#define TOOL 1\n", 0o644),
            WorkspaceFile("targets/demo/kernel/orphan.c", b"int orphan;\n", 0o644),
        )
        first = WorkspaceSnapshot(common, "a" * 64)
        header_changed = WorkspaceSnapshot(
            (*common[:2], WorkspaceFile(common[2].path, b"#define TOOL 2\n", 0o644), common[3]),
            "b" * 64,
        )
        orphan_changed = WorkspaceSnapshot(
            (*common[:3], WorkspaceFile(common[3].path, b"int changed;\n", 0o644)),
            "c" * 64,
        )
        bootstrap_changed = WorkspaceSnapshot(
            (common[0], WorkspaceFile(common[1].path, b"int changed;\n", 0o644), *common[2:]),
            "d" * 64,
        )
        assert (check_scope_closure_digest("c", first)) != (
            check_scope_closure_digest("c", header_changed)
        )
        assert (check_scope_closure_digest("c", first)) == (
            check_scope_closure_digest("c", orphan_changed)
        )
        assert (check_scope_closure_digest("c", first)) != (
            check_scope_closure_digest("c", bootstrap_changed)
        )

    def test_aport_c_and_header_invalidate_c_scope_without_runtime_selection(self) -> None:
        """Track every C/H input from an aport that may not be in the rootfs."""
        first = WorkspaceSnapshot(
            (
                WorkspaceFile("scripts/fplinux_cli/quality/source.py", b"checker\n", 0o755),
                WorkspaceFile(
                    "alpine/aports/local-only/local-only.c", b"int local_only;\n", 0o644
                ),
                WorkspaceFile(
                    "alpine/aports/local-only/local-only.h", b"#define LOCAL_ONLY 1\n", 0o644
                ),
            ),
            "a" * 64,
        )
        source_changed = WorkspaceSnapshot(
            (
                first.files[0],
                WorkspaceFile("alpine/aports/local-only/local-only.c", b"int changed;\n", 0o644),
                first.files[2],
            ),
            "b" * 64,
        )
        header_changed = WorkspaceSnapshot(
            (
                first.files[0],
                first.files[1],
                WorkspaceFile(
                    "alpine/aports/local-only/local-only.h", b"#define LOCAL_ONLY 2\n", 0o644
                ),
            ),
            "c" * 64,
        )
        assert (check_scope_closure_digest("c", first)) != (
            check_scope_closure_digest("c", source_changed)
        )
        assert (check_scope_closure_digest("c", first)) != (
            check_scope_closure_digest("c", header_changed)
        )

    @pytest.mark.parametrize("index", [4, 5], ids=("platform-packages", "target-packages"))
    def test_alpine_scope_tracks_each_present_apkbuild(self, index: int) -> None:
        """Track every aport and both package-selection manifest layers."""
        first = WorkspaceSnapshot(
            (
                WorkspaceFile("scripts/fplinux_cli/quality/source.py", b"checker\n", 0o755),
                WorkspaceFile("alpine.lock.toml", b"lock\n", 0o644),
                WorkspaceFile("alpine/abuild.conf", b"abuild\n", 0o644),
                WorkspaceFile("alpine/aports/local-only/APKBUILD", b"first\n", 0o644),
                WorkspaceFile("platforms/demo/platform.toml", b"platform packages\n", 0o644),
                WorkspaceFile("targets/demo/target.toml", b"target packages\n", 0o644),
            ),
            "a" * 64,
        )
        changed = WorkspaceSnapshot(
            (
                *first.files[:3],
                WorkspaceFile(first.files[3].path, b"second\n", 0o644),
                *first.files[4:],
            ),
            "b" * 64,
        )
        assert (check_scope_closure_digest("alpine", first)) != (
            check_scope_closure_digest("alpine", changed)
        )
        files = list(first.files)
        files[index] = WorkspaceFile(files[index].path, b"changed packages\n", 0o644)
        assert (check_scope_closure_digest("alpine", first)) != (
            check_scope_closure_digest("alpine", WorkspaceSnapshot(tuple(files), "c" * 64))
        )

    def test_shell_scope_tracks_extensionless_and_openrc_sources(self) -> None:
        """Track shell sources matching the checker, including OpenRC init scripts."""
        base = WorkspaceSnapshot(
            (
                WorkspaceFile("scripts/fplinux_cli/quality/source.py", b"checker\n", 0o755),
                WorkspaceFile("tool", b"  #!/bin/sh  \necho ok\n", 0o755),
                WorkspaceFile("service.initd", b"#!/sbin/openrc-run\ncommand=/bin/true\n", 0o755),
                WorkspaceFile("helper.inc", b"first\n", 0o644),
            ),
            "a" * 64,
        )
        changed_tool = WorkspaceSnapshot(
            (
                base.files[0],
                WorkspaceFile("tool", b"  #!/bin/sh  \necho changed\n", 0o755),
                base.files[2],
            ),
            "b" * 64,
        )
        assert (check_scope_closure_digest("shell", base)) != (
            check_scope_closure_digest("shell", changed_tool)
        )
        changed_initd = WorkspaceSnapshot(
            (
                base.files[0],
                base.files[1],
                WorkspaceFile("service.initd", b"#!/sbin/openrc-run\ncommand=/bin/false\n", 0o755),
                base.files[3],
            ),
            "c" * 64,
        )
        environment_generation = "e" * 64
        first_recipe = check_scope_receipt_recipe(
            "shell",
            check_scope_closure_digest("shell", base),
            environment_generation=environment_generation,
            orchestration_recipe="f" * 64,
        )
        initd_recipe = check_scope_receipt_recipe(
            "shell",
            check_scope_closure_digest("shell", changed_initd),
            environment_generation=environment_generation,
            orchestration_recipe="f" * 64,
        )
        with tempfile.TemporaryDirectory() as temporary:
            cache = Path(temporary)
            publish_success_receipt(cache, first_recipe)
            assert receipt_matches(cache, first_recipe)
            assert not (receipt_matches(cache, initd_recipe))
        external = WorkspaceSnapshot(
            (*base.files, WorkspaceFile(".shellcheckrc", b"external-sources=true\n", 0o644)),
            "g" * 64,
        )
        external_changed = WorkspaceSnapshot(
            (
                external.files[0],
                external.files[1],
                external.files[2],
                WorkspaceFile("helper.inc", b"second\n", 0o644),
                external.files[4],
            ),
            "h" * 64,
        )
        assert (check_scope_closure_digest("shell", external)) != (
            check_scope_closure_digest("shell", external_changed)
        )

    @pytest.mark.parametrize(
        ("scope", "path", "expected_hit"),
        [
            ("metadata", "commitlint.config.mjs", False),
            ("metadata", ".github/workflows/demo.yml", False),
            ("metadata", "platforms/demo/target-template/target.toml.in", False),
            ("metadata", ".vale.ini", False),
            ("metadata", "other.mjs", True),
            ("metadata", "other.JSON", True),
            ("metadata", "package-lock.json", True),
            ("shell", "alpine/abuild.conf", False),
            ("shell", "lib/fplinux-shared/build-tinycbor-static.sh", False),
            ("shell", "launcher.sh.in", False),
            ("shell", "other.conf", True),
            ("shell", "package-lock.json", True),
        ],
        ids=(
            "metadata-commitlint",
            "metadata-workflow",
            "metadata-template",
            "metadata-vale",
            "metadata-unrelated-script",
            "metadata-unsupported-json",
            "metadata-npm-lock",
            "shell-abuild",
            "shell-tinycbor-fragment",
            "shell-template",
            "shell-unrelated-config",
            "shell-npm-lock",
        ),
    )
    def test_configuration_receipts_follow_the_files_checked_by_each_scope(
        self, scope: str, path: str, *, expected_hit: bool
    ) -> None:
        """Relevant edits miss while unsupported neighbors and npm's lock remain hits."""
        inputs_by_scope = {
            "metadata": (
                {
                    "commitlint.config.mjs": b"export default {};\n",
                    ".github/workflows/demo.yml": b"name: Demo\n",
                    "platforms/demo/target-template/target.toml.in": b'name = "@DEVICE@"\n',
                    ".vale.ini": b"[*.md]\nBasedOnStyles = Vale\n",
                },
                {"other.mjs": b"export default {};\n", "other.JSON": b"{}\n"},
            ),
            "shell": (
                {
                    "alpine/abuild.conf": b"CFLAGS=-Os\n",
                    "lib/fplinux-shared/build-tinycbor-static.sh": b"build_tinycbor() { :; }\n",
                    "launcher.sh.in": b"#!/bin/sh\nprintf '%s\\n' '@NAME@'\n",
                },
                {"other.conf": b"setting=value\n"},
            ),
        }

        def recipe(scope: str, contents: dict[str, bytes]) -> CheckReceiptRecipe:
            snapshot = WorkspaceSnapshot(
                tuple(WorkspaceFile(path, data, 0o644) for path, data in contents.items()),
                "a" * 64,
            )
            return check_scope_receipt_recipe(
                scope,
                check_scope_closure_digest(scope, snapshot),
                environment_generation="b" * 64,
                orchestration_recipe="c" * 64,
            )

        with tempfile.TemporaryDirectory() as temporary:
            cache = Path(temporary)
            checked, unsupported = inputs_by_scope[scope]
            unrelated = {**unsupported, "package-lock.json": b"{}\n"}
            contents = {**checked, **unrelated}
            publish_success_receipt(cache, recipe(scope, contents))
            assert receipt_matches(cache, recipe(scope, contents))
            changed = {**contents, path: contents[path] + b"\n"}
            assert receipt_matches(cache, recipe(scope, changed)) == expected_hit
