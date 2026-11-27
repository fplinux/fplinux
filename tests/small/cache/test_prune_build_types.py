# SPDX-License-Identifier: GPL-2.0-only
"""Keep the Alpine outputs needed by both build types."""

from __future__ import annotations

import io
import tarfile
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.alpine import packages, rootfs, rootfs_state, signing
from fplinux_cli.alpine.recipes import alpine_package_recipe, alpine_rootfs_recipe
from fplinux_cli.alpine.selection import (
    aport_build_order,
    local_runtime_closure,
    selected_applications,
    selected_base_packages,
)
from fplinux_cli.artifacts.release import current_release_context
from fplinux_cli.build.kernel.display import display_brightness_recipe
from fplinux_cli.cache.prune import alpine as prune_alpine
from fplinux_cli.cache.prune.operations import (
    discard_obsolete_apks,
    discard_obsolete_rootfs,
)
from fplinux_cli.device_data import inputs as firmware_inputs
from fplinux_cli.environment.definition import (
    environment_artifact_recipe_digest,
    environment_recipe_digest,
)
from fplinux_cli.environment.state import EnvironmentState, publish_environment_state
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.targets import load_target

from tests.small.cache.prune_fixtures import patch_prune_discovery

if TYPE_CHECKING:
    from pathlib import Path


def _publish_rootfs(cache: Path, recipe: str) -> Path:
    output = cache / "rootfs" / recipe
    output.mkdir(parents=True)
    (output / "rootfs.cpio").write_bytes(b"rootfs\n")
    (output / "initramfs.cpio").write_bytes(b"initramfs\n")
    rootfs_state.write_receipt(output, recipe)
    return output


def _publish_apk(cache: Path, name: str, environment_recipe: str, signing_key: str) -> None:
    slot = cache / "apks" / name
    slot.mkdir(parents=True)
    apk = slot / f"{name}-1-r0.apk"
    metadata = f"pkgname = {name}\n".encode()
    with tarfile.open(apk, "w:gz") as archive:
        info = tarfile.TarInfo(".PKGINFO")
        info.size = len(metadata)
        archive.addfile(info, io.BytesIO(metadata))
    recipe = alpine_package_recipe(name, environment_recipe, signing_key)
    packages._write_package_receipt(slot, recipe, [apk])  # noqa: SLF001 -- package producer.


def test_after_build_cleanup_retains_release_and_debug_rootfs_layers_and_apks(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """Prepare current producer receipts, then verify retention and debug cache reuse."""
    cache = tmp_path / "data"
    monkeypatch.setenv("HOME", str(tmp_path / "home"))
    monkeypatch.setenv("XDG_DATA_HOME", str(tmp_path / "home"))
    monkeypatch.setenv("LOCALAPPDATA", str(tmp_path / "home"))
    monkeypatch.setenv("FPLINUX_DATA_DIR", str(cache))
    public_key = signing.signing_public_key(cache)
    public_key.parent.mkdir(parents=True)
    public_key.write_bytes(b"test public key\n")
    public_key.with_suffix("").write_bytes(b"test private key\n")
    signing_key = signing.signing_key_identity(cache)
    source_recipe = environment_recipe_digest()
    publish_environment_state(cache, EnvironmentState(source_recipe, "a" * 64, "b" * 64))
    environment_recipe = environment_artifact_recipe_digest(source_recipe, "b" * 64)
    release = current_release_context()
    monkeypatch.setattr(prune_alpine, "current_release_context", lambda: release)
    monkeypatch.setattr(rootfs, "current_release_context", lambda: release)
    platform = load_platform("ums9117")
    retained: dict[str, Path] = {}
    packages_by_build_type: dict[str, tuple[str, ...]] = {}
    applications_by_build_type: dict[str, tuple[str, ...]] = {}
    for build_type in ("release", "debug"):
        target = load_target("nokia-ta1618", build_type=build_type)
        applications = selected_applications(target)
        base_packages = rootfs.shared_ram_packages(platform, target)
        assert base_packages is not None
        packages_by_build_type[build_type] = base_packages
        applications_by_build_type[build_type] = applications
        base_recipe = alpine_rootfs_recipe(
            environment_recipe,
            signing_key,
            base_packages,
            release=release,
            applications=applications,
        )
        retained[f"{build_type} shared RAM rootfs"] = _publish_rootfs(cache, base_recipe)
        recipe = alpine_rootfs_recipe(
            environment_recipe,
            signing_key,
            selected_base_packages(platform, target),
            release=release,
            applications=applications,
            display_brightness=target.get("display_brightness"),
            display_brightness_recipe=display_brightness_recipe("nokia-ta1618", target),
        )
        retained[f"{build_type} board RAM rootfs"] = _publish_rootfs(
            cache, rootfs_state.layered_rootfs_recipe(recipe, base_recipe)
        )
        qin_platform = load_platform("sc9820e")
        qin = load_target("xiaomi-qin-1s-plus", build_type=build_type)
        qin_recipe = alpine_rootfs_recipe(
            environment_recipe,
            signing_key,
            selected_base_packages(qin_platform, qin),
            release=release,
            applications=selected_applications(qin),
            display_brightness=qin.get("display_brightness"),
        )
        retained[f"{build_type} Qin RAM rootfs"] = _publish_rootfs(cache, qin_recipe)

        profile = "microsd-uboot"
        for name, card_platform in (
            ("nokia-ta1618", platform),
            ("xiaomi-qin-1s-plus", qin_platform),
        ):
            card = load_target(name, profile, build_type=build_type)
            board_packages = selected_base_packages(card_platform, card)
            shared_packages = rootfs.shared_card_packages(card_platform, card)
            assert shared_packages is not None
            brightness = card.get("display_brightness")
            brightness_recipe = display_brightness_recipe(name, card)
            board_recipe = alpine_rootfs_recipe(
                environment_recipe,
                signing_key,
                board_packages,
                release=release,
                applications=selected_applications(card),
                display_brightness=brightness,
                display_brightness_recipe=brightness_recipe,
                root_kind="external",
                card_profile=profile,
            )
            shared_recipe = alpine_rootfs_recipe(
                environment_recipe,
                signing_key,
                shared_packages,
                release=release,
                root_kind="external",
                card_profile=profile,
            )
            install_recipe = alpine_rootfs_recipe(
                environment_recipe,
                signing_key,
                board_packages,
                release=release,
                display_brightness=brightness,
                display_brightness_recipe=brightness_recipe,
                root_kind="external",
                card_profile=profile,
            )
            for layer, recipe in (
                ("factory", board_recipe),
                ("shared", shared_recipe),
                ("install", install_recipe),
            ):
                output = rootfs_state.rootfs_output(cache, recipe)
                if not output.exists():
                    output = _publish_rootfs(cache, recipe)
                retained[f"{build_type} {name} card {layer} rootfs"] = output

    debug_base_packages = packages_by_build_type["debug"]
    debug_applications = applications_by_build_type["debug"]
    debug_packages = (*debug_base_packages, *local_runtime_closure(debug_applications))
    for name in aport_build_order(debug_packages):
        _publish_apk(cache, name, environment_recipe, signing_key)
    debug_apk = cache / "apks/fplinux-debug-tools/fplinux-debug-tools-1-r0.apk"
    stale_rootfs = _publish_rootfs(cache, "1" * 64)
    stale_apk = cache / "apks/fplinux-obsolete"
    stale_apk.mkdir()

    with patch_prune_discovery(
        "discover_targets", return_value=("nokia-ta1618", "xiaomi-qin-1s-plus")
    ):
        discard_obsolete_rootfs(cache)
        discard_obsolete_apks(cache)

    assert not stale_rootfs.exists()
    assert not stale_apk.exists()
    expected = {
        **{label: path / "rootfs.cpio" for label, path in retained.items()},
        "fplinux-debug-tools APK": debug_apk,
    }
    missing = [label for label, path in expected.items() if not path.is_file()]
    assert missing == []
    for output in retained.values():
        assert (output / "rootfs.cpio").read_bytes() == b"rootfs\n"

    monkeypatch.setenv("FPLINUX_ENVIRONMENT_ARTIFACT_RECIPE", environment_recipe)
    monkeypatch.setattr(rootfs, "CACHE", cache)
    monkeypatch.setattr(packages, "CACHE", cache)
    monkeypatch.setattr(signing, "CACHE", cache)

    def unexpected_download(*_args: object, **_kwargs: object) -> None:
        pytest.fail("the second debug rootfs request should reuse the cached shared RAM layer")

    monkeypatch.setattr(rootfs, "acquire_source", unexpected_download)
    cached_rootfs, output, _recipe, _bundled = rootfs.build_rootfs(
        1, debug_base_packages, applications=debug_applications
    )
    assert output == retained["debug shared RAM rootfs"]
    assert cached_rootfs.read_bytes() == b"rootfs\n"


def test_prune_classifies_board_source_changes_for_each_profile(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    cache = tmp_path / "data"
    public_key = signing.signing_public_key(cache)
    public_key.parent.mkdir(parents=True)
    public_key.write_bytes(b"test public key\n")
    source_recipe = environment_recipe_digest()
    publish_environment_state(cache, EnvironmentState(source_recipe, "a" * 64, "b" * 64))
    environment = environment_artifact_recipe_digest(source_recipe, "b" * 64)
    signing_key = signing.signing_key_identity(cache)
    platform = load_platform("ums9117")
    configs = [
        load_target("nokia-ta1618", profile, build_type=build_type)
        for profile in ("default", "microsd-uboot")
        for build_type in ("release", "debug")
    ]
    source = tmp_path / "source"
    source.mkdir()
    (source / "VERSION").write_text("1.0.0\n")
    board = source / "targets/nokia-ta1618/linux/overlay/arch/arm/boot/dts/unisoc/board.dts"
    board.parent.mkdir(parents=True)
    board.write_text("brightness = <1>;\n")
    monkeypatch.setattr(
        prune_alpine,
        "_current_targets",
        lambda: iter(("nokia-ta1618", config, platform) for config in configs),
    )
    monkeypatch.setattr(firmware_inputs, "capture_external_device_data", lambda *_: {})
    monkeypatch.setattr(prune_alpine, "selected_base_packages", lambda *_: ())
    monkeypatch.setattr(prune_alpine, "selected_applications", lambda *_: ())
    monkeypatch.setattr(prune_alpine, "shared_ram_packages", lambda *_: None)
    monkeypatch.setattr(prune_alpine, "shared_card_packages", lambda *_: None)
    monkeypatch.setattr(
        prune_alpine, "current_release_context", lambda: current_release_context(source)
    )

    def producer_recipes() -> set[str]:
        result = set()
        release = current_release_context(source)
        for config in configs:
            root_kind = config["linux"]["root"]["kind"]
            result.add(
                alpine_rootfs_recipe(
                    environment,
                    signing_key,
                    (),
                    release=release,
                    display_brightness={"backlight": "screen", "levels": list(range(11))},
                    display_brightness_recipe=display_brightness_recipe("nokia-ta1618", config),
                    root_kind=root_kind,
                    card_profile=config["profile"] if root_kind == "external" else None,
                )
            )
        return result

    marker = display_brightness_recipe("nokia-ta1618", configs[0])
    release_before = current_release_context(source)
    original = producer_recipes()
    for recipe in original:
        _publish_rootfs(cache, recipe)
    assert {entry.action for entry in prune_alpine.rootfs_entries(cache)} == {"protected"}
    board.write_text("brightness = <2>;\n")
    assert display_brightness_recipe("nokia-ta1618", configs[0]) == marker
    assert current_release_context(source).release_id != release_before.release_id
    changed = producer_recipes()
    assert changed.isdisjoint(original)
    for recipe in changed:
        _publish_rootfs(cache, recipe)
    actions = {entry.path: entry.action for entry in prune_alpine.rootfs_entries(cache)}
    assert all(actions[f"rootfs/{recipe}"] == "candidate" for recipe in original)
    assert all(actions[f"rootfs/{recipe}"] == "protected" for recipe in changed)
