# SPDX-License-Identifier: GPL-2.0-only
"""Rootfs prune selection and automatic generation cleanup."""

from __future__ import annotations

from typing import TYPE_CHECKING
from unittest import mock

import fplinux_cli.alpine.recipes as alpine_recipes
import fplinux_cli.alpine.signing as alpine_signing
import fplinux_cli.cache.prune.alpine as prune_alpine
import fplinux_cli.cache.prune.operations as prune_operations
import fplinux_cli.device_data.inputs as firmware_inputs
import pytest
from fplinux_cli.artifacts.release import current_release_context
from fplinux_cli.cache.prune.operations import apply_prune, plan_prune
from fplinux_cli.environment.definition import environment_artifact_recipe_digest
from fplinux_cli.environment.state import EnvironmentState, publish_environment_state

from tests.small.cache.prune_fixtures import patch_prune_discovery

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.artifacts.release_identity import ReleaseContext


@pytest.fixture
def phone_store_root(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    """Keep selected firmware independent of the user's personal phone store."""
    monkeypatch.setenv("HOME", str(tmp_path / "home"))
    monkeypatch.setenv("XDG_DATA_HOME", str(tmp_path / "data"))
    monkeypatch.setenv("LOCALAPPDATA", str(tmp_path / "local"))
    return tmp_path / "data/fplinux/phones/phone"


class RootfsPruneTests:
    """Exercise prune planning and application on isolated cache trees."""

    @staticmethod
    def test_superseded_rootfs_is_a_candidate_and_all_current_are_protected(
        tmp_path: Path,
    ) -> None:
        """Every current target package selection protects its rootfs recipe."""
        cache = tmp_path / ".cache"
        public_key = alpine_signing.signing_public_key(cache)
        public_key.parent.mkdir(parents=True)
        public_key.write_bytes(b"public-key\n")
        publish_environment_state(cache, EnvironmentState("a" * 64, "b" * 64, "b" * 64))
        first_packages = ("package-a",)
        second_packages = ("package-a", "package-b")
        first_recipe = "1" * 64
        second_recipe = "2" * 64
        current = {first_recipe, second_recipe}
        stale = cache / "rootfs" / ("0" * 64)
        stale.mkdir(parents=True)
        (stale / "rootfs.cpio").write_bytes(b"stale")
        for recipe in current:
            (cache / "rootfs" / recipe).mkdir(parents=True)

        target_configs = {
            "first": {
                "platform": "platform-a",
                "linux": {"root": {"kind": "initramfs"}},
                "display": {"panel": None},
                "device_data": {"groups": {}},
            },
            "second": {
                "platform": "platform-b",
                "linux": {"root": {"kind": "initramfs"}},
                "display": {"panel": None},
                "device_data": {"groups": {}},
                "display_brightness": {
                    "backlight": "second-backlight",
                    "levels": [0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20],
                },
            },
        }
        platform_configs: dict[str, dict[str, object]] = {
            "platform-a": {"rootfs": {"shared_ram": False}},
            "platform-b": {"rootfs": {"shared_ram": False}},
        }
        package_selections = {
            "platform-a": first_packages,
            "platform-b": second_packages,
        }

        def rootfs_recipe(  # noqa: PLR0913 -- match the rootfs recipe's significant inputs.
            _environment_recipe: str,
            _signing_key: str,
            packages: tuple[str, ...],
            *,
            release: ReleaseContext,
            applications: tuple[str, ...],
            firmware_inputs: tuple[firmware_inputs.FirmwareInput, ...],
            display_brightness: dict[str, object] | None,
            display_brightness_recipe: str | None,
            root_kind: str,
            card_profile: str | None,
        ) -> str:
            assert release == current_release_context()
            assert not applications
            assert (root_kind) == ("initramfs")
            assert card_profile is None
            assert display_brightness_recipe is None
            assert (firmware_inputs) == (())
            assert (display_brightness) == (
                target_configs["first" if packages == first_packages else "second"].get(
                    "display_brightness"
                )
            )
            return {
                first_packages: first_recipe,
                second_packages: second_recipe,
            }[packages]

        with (
            patch_prune_discovery("discover_targets", return_value=("first", "second")),
            patch_prune_discovery("discover_profiles", return_value=("default",)),
            mock.patch.object(
                prune_alpine,
                "load_target",
                side_effect=lambda target, _profile, **_kwargs: target_configs[target],
            ),
            mock.patch.object(
                prune_alpine,
                "load_platform",
                side_effect=lambda platform: platform_configs[platform],
            ),
            mock.patch.object(
                prune_alpine,
                "selected_base_packages",
                side_effect=lambda _platform, target: package_selections[target["platform"]],
            ),
            mock.patch.object(
                prune_alpine,
                "alpine_rootfs_recipe",
                side_effect=rootfs_recipe,
            ),
            mock.patch.object(
                prune_alpine,
                "environment_recipe_digest",
                return_value="a" * 64,
            ),
        ):
            plan = plan_prune(cache)
            decisions = {entry.path: entry.action for entry in plan.entries}

            assert (decisions[f"rootfs/{'0' * 64}"]) == ("candidate")
            assert ({path for path, action in decisions.items() if action == "protected"}) == (
                {f"rootfs/{recipe}" for recipe in current}
            )
            apply_prune(cache)
        assert not (stale.exists())
        assert all((cache / "rootfs" / recipe).exists() for recipe in current)

    @staticmethod
    def test_missing_signing_key_protects_existing_rootfs(tmp_path: Path) -> None:
        """Never prune rootfs generations when their package-signing input is unknown."""
        cache = tmp_path / ".cache"
        publish_environment_state(cache, EnvironmentState("a" * 64, "b" * 64, "b" * 64))
        existing = cache / "rootfs" / ("1" * 64)
        existing.mkdir(parents=True)
        with (
            patch_prune_discovery("discover_targets", return_value=("phone",)),
            patch_prune_discovery("discover_profiles", return_value=("default",)),
            mock.patch.object(
                prune_alpine,
                "load_target",
                return_value={
                    "platform": "platform",
                    "linux": {"root": {"kind": "initramfs"}},
                    "display": {"panel": None},
                    "device_data": {"groups": {}},
                },
            ),
            mock.patch.object(
                prune_alpine, "load_platform", return_value={"rootfs": {"shared_ram": False}}
            ),
            mock.patch.object(prune_alpine, "selected_base_packages", return_value=()),
            mock.patch.object(prune_alpine, "alpine_rootfs_recipe", return_value="0" * 64),
            mock.patch.object(prune_alpine, "environment_recipe_digest", return_value="a" * 64),
        ):
            plan = plan_prune(cache)
        assert (len(plan.entries)) == (1)
        assert (plan.entries[0].action) == ("protected")
        assert ("rootfs recipes") in (plan.entries[0].reason)

    @staticmethod
    def test_partial_device_data_group_protects_existing_rootfs(
        tmp_path: Path, phone_store_root: Path
    ) -> None:
        """A selected but incomplete private group makes the current recipe unknown."""
        cache = tmp_path / ".cache"
        public_key = alpine_signing.signing_public_key(cache)
        public_key.parent.mkdir(parents=True)
        public_key.write_bytes(b"public-key\n")
        publish_environment_state(cache, EnvironmentState("a" * 64, "b" * 64, "b" * 64))
        existing = cache / "rootfs" / ("1" * 64)
        existing.mkdir(parents=True)
        phone = phone_store_root / "phone"
        bluetooth = phone / "groups/bluetooth"
        bluetooth.mkdir(parents=True)
        (bluetooth / "present.bin").write_bytes(b"present!")
        target_config = {
            "platform": "platform",
            "linux": {"root": {"kind": "initramfs"}},
            "display": {"panel": None},
            "device_data": {
                "groups": {
                    "bluetooth": [
                        {
                            "source": "present.bin",
                            "destination": "chip/present.bin",
                            "size": 8,
                        },
                        {
                            "source": "missing.bin",
                            "destination": "chip/missing.bin",
                            "size": 8,
                        },
                    ]
                }
            },
        }

        with (
            patch_prune_discovery("discover_targets", return_value=("phone",)),
            patch_prune_discovery("discover_profiles", return_value=("default",)),
            mock.patch.object(prune_alpine, "load_target", return_value=target_config),
            mock.patch.object(
                prune_alpine, "load_platform", return_value={"rootfs": {"shared_ram": False}}
            ),
            mock.patch.object(prune_alpine, "selected_base_packages", return_value=()),
            mock.patch.object(prune_alpine, "alpine_rootfs_recipe", return_value="0" * 64),
            mock.patch.object(
                prune_alpine,
                "environment_recipe_digest",
                return_value="a" * 64,
            ),
        ):
            plan = plan_prune(cache)

        assert (len(plan.entries)) == (1)
        assert (plan.entries[0].action) == ("protected")
        assert ("rootfs recipes") in (plan.entries[0].reason)
        assert existing.exists()

    @staticmethod
    def test_current_rootfs_recipes_include_each_declared_profile(
        tmp_path: Path, phone_store_root: Path
    ) -> None:
        """One profile-only rootfs remains protected even when default differs."""
        cache = tmp_path / ".cache"
        public_key = alpine_signing.signing_public_key(cache)
        public_key.parent.mkdir(parents=True)
        public_key.write_bytes(b"public-key\n")
        publish_environment_state(cache, EnvironmentState("a" * 64, "b" * 64, "b" * 64))
        default_recipe = "3" * 64
        profile_recipe = "4" * 64
        clean_profile_recipe = "7" * 64
        for recipe in (default_recipe, profile_recipe, clean_profile_recipe):
            (cache / "rootfs" / recipe).mkdir(parents=True)
        device_data = phone_store_root
        firmware_directory = device_data / "phone/groups/bluetooth"
        firmware_directory.mkdir(parents=True)
        (firmware_directory / "controller.bin").write_bytes(b"firmware")

        def target_config(
            _target: str, profile: str | None = None, *, build_type: str = "release"
        ) -> dict[str, object]:
            card = profile == "microsd-uboot"
            firmware = (
                [
                    {
                        "source": "controller.bin",
                        "destination": "chip/controller.bin",
                        "size": 8,
                    }
                ]
                if card
                else []
            )
            return {
                "platform": "platform",
                "profile": profile,
                "build_type": build_type,
                "linux": {"root": {"kind": "external" if card else "initramfs"}},
                "display": {"panel": None},
                "device_data": {
                    "groups": (
                        {
                            "bluetooth": firmware,
                        }
                        if firmware
                        else {}
                    )
                },
            }

        def selected_packages(
            _platform: dict[str, object], config: dict[str, object]
        ) -> tuple[str, ...]:
            return ("package-host",) if config["profile"] == "microsd-uboot" else ("package-base",)

        def rootfs_recipe(  # noqa: PLR0913 -- match the rootfs recipe's significant inputs.
            _image: str,
            _key: str,
            packages: tuple[str, ...],
            *,
            release: ReleaseContext,
            applications: tuple[str, ...],
            firmware_inputs: tuple[firmware_inputs.FirmwareInput, ...],
            display_brightness: dict[str, object] | None,
            display_brightness_recipe: str | None,
            root_kind: str,
            card_profile: str | None,
        ) -> str:
            assert release == current_release_context()
            assert not applications
            assert (display_brightness) is None
            assert display_brightness_recipe is None
            assert (root_kind) == ("external" if packages == ("package-host",) else "initramfs")
            assert card_profile == ("microsd-uboot" if packages == ("package-host",) else None)
            recipes: dict[tuple[str, ...], str] = {
                ("package-base",): default_recipe,
                ("package-host",): profile_recipe,
            }
            if packages == ("package-base",):
                assert (firmware_inputs) == (())
            elif not firmware_inputs:
                return clean_profile_recipe
            else:
                assert (len(firmware_inputs)) == (1)
                assert (firmware_inputs[0].contents) == (b"firmware")
            return recipes[packages]

        with (
            patch_prune_discovery("discover_targets", return_value=("phone",)),
            patch_prune_discovery("discover_profiles", return_value=("default", "microsd-uboot")),
            mock.patch.object(prune_alpine, "load_target", side_effect=target_config),
            mock.patch.object(
                prune_alpine, "load_platform", return_value={"rootfs": {"shared_ram": False}}
            ),
            mock.patch.object(
                prune_alpine,
                "selected_base_packages",
                side_effect=selected_packages,
            ),
            mock.patch.object(prune_alpine, "shared_card_packages", return_value=None),
            mock.patch.object(prune_alpine, "alpine_rootfs_recipe", side_effect=rootfs_recipe),
            mock.patch.object(
                prune_alpine,
                "environment_recipe_digest",
                return_value="a" * 64,
            ),
        ):
            plan = plan_prune(cache)

        decisions = {entry.path: entry.action for entry in plan.entries}
        assert (decisions[f"rootfs/{default_recipe}"]) == ("protected")
        assert (decisions[f"rootfs/{profile_recipe}"]) == ("protected")
        assert (decisions[f"rootfs/{clean_profile_recipe}"]) == ("protected")

    @staticmethod
    def test_automatic_rootfs_cleanup_removes_only_superseded_generations(tmp_path: Path) -> None:
        """Targeted cleanup bounds rootfs state without invoking broad prune."""
        cache = tmp_path / ".cache"
        public_key = alpine_signing.signing_public_key(cache)
        public_key.parent.mkdir(parents=True)
        public_key.write_bytes(b"public-key\n")
        publish_environment_state(cache, EnvironmentState("a" * 64, "b" * 64, "b" * 64))
        current = "5" * 64
        stale = "6" * 64
        for recipe in (current, stale):
            (cache / "rootfs" / recipe).mkdir(parents=True)

        with (
            patch_prune_discovery("discover_targets", return_value=("phone",)),
            patch_prune_discovery("discover_profiles", return_value=("default",)),
            mock.patch.object(
                prune_alpine,
                "load_target",
                return_value={
                    "platform": "platform",
                    "linux": {"root": {"kind": "initramfs"}},
                    "display": {"panel": None},
                    "device_data": {"groups": {}},
                },
            ),
            mock.patch.object(
                prune_alpine, "load_platform", return_value={"rootfs": {"shared_ram": False}}
            ),
            mock.patch.object(
                prune_alpine,
                "selected_base_packages",
                return_value=("package",),
            ),
            mock.patch.object(prune_alpine, "alpine_rootfs_recipe", return_value=current),
            mock.patch.object(
                prune_alpine,
                "environment_recipe_digest",
                return_value="a" * 64,
            ),
        ):
            removed = prune_operations.discard_obsolete_rootfs(cache)

        assert (removed) == ((f"rootfs/{stale}",))
        assert (cache / "rootfs" / current).exists()
        assert not ((cache / "rootfs" / stale).exists())

    @staticmethod
    @pytest.mark.parametrize("root_kind", ["initramfs", "external"])
    def test_automatic_rootfs_cleanup_retains_normal_and_without_device_data_variants(
        tmp_path: Path, phone_store_root: Path, root_kind: str
    ) -> None:
        """Cleanup retains a firmware-free root and the current rootfs radio delivery."""
        cache = tmp_path / ".cache"
        public_key = alpine_signing.signing_public_key(cache)
        public_key.parent.mkdir(parents=True)
        public_key.write_bytes(b"public-key\n")
        publish_environment_state(cache, EnvironmentState("a" * 64, "b" * 64, "b" * 64))
        groups = {
            "bluetooth": [
                {"source": "bluetooth.bin", "destination": "chip/bluetooth.bin", "size": 9}
            ],
            "fm-radio": [{"source": "radio.bin", "destination": "chip/radio.bin", "size": 5}],
            "audio-profile": [{"source": "audio.bin", "destination": "chip/audio.bin", "size": 5}],
        }
        device_data = phone_store_root
        for group, filename, contents in (
            ("bluetooth", "bluetooth.bin", b"bluetooth"),
            ("fm-radio", "radio.bin", b"radio"),
            ("audio-profile", "audio.bin", b"audio"),
        ):
            directory = device_data / "phone/groups" / group
            directory.mkdir(parents=True)
            (directory / filename).write_bytes(contents)
        captured = firmware_inputs.capture_external_device_data("phone", groups)
        environment_recipe = environment_artifact_recipe_digest("a" * 64, "b" * 64)
        signing_key = alpine_signing.signing_key_identity(cache)
        profile = "microsd-uboot" if root_kind == "external" else "default"

        def recipe_for(*selected_groups: str) -> str:
            selected = tuple(item for group in selected_groups for item in captured[group])
            return alpine_recipes.alpine_rootfs_recipe(
                environment_recipe,
                signing_key,
                (),
                release=current_release_context(),
                firmware_inputs=selected,
                root_kind=root_kind,
                card_profile=profile if root_kind == "external" else None,
            )

        without_firmware = recipe_for()
        with_radio_firmware = recipe_for("bluetooth", "fm-radio")
        current = {without_firmware}
        if root_kind == "external":
            current.add(with_radio_firmware)
        bluetooth_only = recipe_for("bluetooth")
        with_audio_profile = recipe_for("bluetooth", "fm-radio", "audio-profile")
        all_recipes = {without_firmware, with_radio_firmware, bluetooth_only, with_audio_profile}
        assert len(all_recipes) == 4
        obsolete = all_recipes - current
        for recipe in all_recipes:
            directory = cache / "rootfs" / recipe
            directory.mkdir(parents=True)
            (directory / "rootfs.cpio").write_bytes(b"rootfs")

        with (
            patch_prune_discovery("discover_targets", return_value=("phone",)),
            patch_prune_discovery("discover_profiles", return_value=(profile,)),
            mock.patch.object(
                prune_alpine,
                "load_target",
                return_value={
                    "platform": "platform",
                    "profile": profile,
                    "linux": {"root": {"kind": root_kind}},
                    "display": {"panel": None},
                    "device_data": {"groups": groups},
                },
            ),
            mock.patch.object(
                prune_alpine, "load_platform", return_value={"rootfs": {"shared_ram": False}}
            ),
            mock.patch.object(prune_alpine, "selected_base_packages", return_value=()),
            mock.patch.object(prune_alpine, "shared_card_packages", return_value=None),
            mock.patch.object(prune_alpine, "environment_recipe_digest", return_value="a" * 64),
        ):
            removed = prune_operations.discard_obsolete_rootfs(cache)

        assert set(removed) == {f"rootfs/{recipe}" for recipe in obsolete}
        assert all((cache / "rootfs" / recipe / "rootfs.cpio").is_file() for recipe in current)
        assert all(not (cache / "rootfs" / recipe).exists() for recipe in obsolete)

    @staticmethod
    def test_automatic_rootfs_cleanup_leaves_a_symlinked_entry_untouched(tmp_path: Path) -> None:
        """Automatic retention never follows or removes an unsafe rootfs cache link."""
        cache = tmp_path / ".cache"
        public_key = alpine_signing.signing_public_key(cache)
        public_key.parent.mkdir(parents=True)
        public_key.write_bytes(b"public-key\n")
        publish_environment_state(cache, EnvironmentState("a" * 64, "b" * 64, "b" * 64))
        stale = cache / "rootfs" / ("6" * 64)
        stale.mkdir(parents=True)
        outside = tmp_path / "outside"
        outside.mkdir()
        sentinel = outside / "sentinel"
        sentinel.write_bytes(b"keep")
        linked = cache / "rootfs" / ("7" * 64)
        linked.symlink_to(outside, target_is_directory=True)

        with (
            patch_prune_discovery("discover_targets", return_value=("phone",)),
            patch_prune_discovery("discover_profiles", return_value=("default",)),
            mock.patch.object(
                prune_alpine,
                "load_target",
                return_value={
                    "platform": "platform",
                    "linux": {"root": {"kind": "initramfs"}},
                    "display": {"panel": None},
                    "device_data": {"groups": {}},
                },
            ),
            mock.patch.object(
                prune_alpine, "load_platform", return_value={"rootfs": {"shared_ram": False}}
            ),
            mock.patch.object(prune_alpine, "selected_base_packages", return_value=()),
            mock.patch.object(prune_alpine, "alpine_rootfs_recipe", return_value="8" * 64),
            mock.patch.object(prune_alpine, "environment_recipe_digest", return_value="a" * 64),
        ):
            removed = prune_operations.discard_obsolete_rootfs(cache)

        assert (removed) == ((f"rootfs/{stale.name}",))
        assert not (stale.exists())
        assert linked.is_symlink()
        assert (sentinel.read_bytes()) == (b"keep")

    @staticmethod
    def test_config_or_selection_failure_protects_existing_rootfs(tmp_path: Path) -> None:
        """An incomplete target inventory never makes an existing rootfs disposable."""
        cache = tmp_path / ".cache"
        public_key = alpine_signing.signing_public_key(cache)
        public_key.parent.mkdir(parents=True)
        public_key.write_bytes(b"public-key\n")
        publish_environment_state(cache, EnvironmentState("a" * 64, "b" * 64, "b" * 64))
        existing = cache / "rootfs" / ("2" * 64)
        existing.mkdir(parents=True)

        with (
            patch_prune_discovery(
                "discover_targets", side_effect=SystemExit("bad target manifest")
            ),
            mock.patch.object(prune_alpine, "environment_recipe_digest", return_value="a" * 64),
        ):
            plan = plan_prune(cache)

        assert (len(plan.entries)) == (1)
        assert (plan.entries[0].action) == ("protected")
        assert ("rootfs recipes") in (plan.entries[0].reason)
