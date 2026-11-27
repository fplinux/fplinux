# SPDX-License-Identifier: GPL-2.0-only
"""Exact originals selected through current package and environment consumers."""

from __future__ import annotations

import base64
import hashlib
import json
import shutil
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import TYPE_CHECKING

import pytest
import tomlkit
from fplinux_cli import common
from fplinux_cli.alpine import registration
from fplinux_cli.dependencies.inputs import (
    DependencyInput,
    acquire_inputs,
    build_source_inputs,
    dependency_selection,
    environment_inputs,
    host_inputs,
    npm_declarations,
)
from fplinux_cli.dependencies.snapshots import require_checkout
from fplinux_cli.environment import setup as env_setup

from tests import ROOT

if TYPE_CHECKING:
    from typing import Any

_FIXTURES = Path(__file__).parents[2] / "fixtures/dependencies"


@dataclass(frozen=True)
class DependencyCheckout:
    """Own one synthetic checkout and its controlled current declarations."""

    root: Path

    def write(self, name: str, text: str) -> None:
        """Write a declaration below the test-owned checkout."""
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def source(self, name: str, *, filename: str, checksum: str) -> None:
        """Append one independently pinned original to the fixture's source catalog."""
        path = self.root / "sources.lock.toml"
        with path.open("a") as stream:
            stream.write(
                f'\n[{name}]\nversion = "1.2.3"\nname = "{filename}"\n'
                f'url = "https://example.invalid/{filename}"\nalgorithm = "sha512"\n'
                f'checksum = "{checksum}"\n'
            )


@pytest.fixture
def dependency_checkout(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> DependencyCheckout:
    """Supply package selection and pinned originals without external state."""
    monkeypatch.setattr(registration, "COMMON_PACKAGES", ("fplinux-base",))
    monkeypatch.setattr(
        registration,
        "LOCAL_BUILD_DEPENDENCIES",
        {"fplinux-bash": ("fplinux-ncurses", "fplinux-readline")},
    )
    shutil.copytree(_FIXTURES / "checkout", tmp_path, dirs_exist_ok=True)
    (tmp_path / "sources.lock.toml.fixture").rename(tmp_path / "sources.lock.toml")
    (tmp_path / "platforms/test-platform/linux/overlay").mkdir(parents=True)
    (tmp_path / "targets/test-phone/linux/overlay").mkdir(parents=True)
    checkout = DependencyCheckout(tmp_path)
    checkout.write(
        "package-lock.json",
        json.dumps(
            {
                "packages": {
                    "": {"devDependencies": {"tool": "3.0.0"}},
                    "node_modules/tool": {
                        "version": "3.0.0",
                        "resolved": "https://example.invalid/tool.tgz",
                        "integrity": "sha512-"
                        + base64.b64encode(bytes.fromhex("11" * 64)).decode(),
                    },
                }
            }
        ),
    )
    for package in (
        "fplinux-base",
        "fplinux-bash",
        "fplinux-ncurses",
        "fplinux-readline",
        "fplinux-libtsm",
        "fplinux-ui",
        "fplinux-font-terminus",
        "fplinux-icons",
        "fplinux-debug-tools",
        "fplinux-soundfont-lite",
    ):
        checkout.write(
            f"alpine/aports/{package}/APKBUILD",
            f'pkgname={package}\npkgver=1\npkgrel=0\narch="armv7"\n',
        )
    return checkout


def test_host_original_has_one_checksum_size_and_cache_slot(
    dependency_checkout: DependencyCheckout,
) -> None:
    inputs, _ = dependency_selection(dependency_checkout.root)
    records = {item.key: item for item in inputs}
    assert records["source:linux_host_libusb"] == DependencyInput(
        "source:linux_host_libusb",
        "https://example.invalid/linux-libusb.tar.gz",
        "1" * 64,
        None,
        "downloads/sources/linux_host_libusb/linux-libusb.tar.gz",
        "source-original",
    )
    assert records["source:windows_host_llvm_mingw"].size == 123
    assert sum(item.url == "https://example.invalid/toolchain.tar.xz" for item in inputs) == 1
    assert records["source:windows_host_python"].size == 456
    assert records["source:windows_driver_libwdi"].sha256 == "4" * 64
    assert all(
        not item.key.startswith(("source:windows_", "source:linux_host_"))
        for item in environment_inputs(dependency_checkout.root)
    )


@pytest.mark.parametrize(
    ("host", "expected"),
    [
        ("linux", {"source:linux_host_libusb"}),
        (
            "windows",
            {
                "source:windows_host_llvm_mingw",
                "source:windows_host_python",
                "source:windows_driver_libwdi",
            },
        ),
    ],
)
def test_host_selection_excludes_other_runtime_originals(
    dependency_checkout: DependencyCheckout, host: str, expected: set[str]
) -> None:
    """Preparing one archive host cannot require the other host's runtime or driver."""
    selected = host_inputs(dependency_checkout.root, host)

    assert {item.key for item in selected} == expected
    assert len({item.destination for item in selected}) == len(selected)


@pytest.mark.parametrize("host", ["linux", "windows"])
def test_target_setup_unions_profile_debug_and_bundle_originals_only(
    dependency_checkout: DependencyCheckout, monkeypatch: pytest.MonkeyPatch, host: str
) -> None:
    """Target preparation includes optional build variants without another board's inputs."""
    checkout = dependency_checkout
    monkeypatch.setattr(common, "ROOT", checkout.root)
    monkeypatch.setattr(env_setup, "ROOT", checkout.root)
    platform = common.load_toml(checkout.root / "platforms/test-platform/platform.toml")
    platform["host"]["runtime_tools"] = {"loader": "loader"}
    platform["uboot"] = {"source": "uboot.lock.toml"}
    monkeypatch.setattr(env_setup, "load_platform", lambda _name: platform)
    checkout.write("uboot.lock.toml", 'source="card_boot"\n')
    checkout.write("targets/test-phone/target.toml", 'platform="test-platform"\n[microsd]\n')
    checkout.write(
        "targets/other-phone/target.toml",
        'platform="test-platform"\n[rootfs]\npackages=["fplinux-other"]\n',
    )
    for package, source in (
        ("fplinux-bash", "phone"),
        ("fplinux-card", "card"),
        ("fplinux-debug-tools", "debug"),
        ("fplinux-bundle", "bundle"),
        ("fplinux-other", "other"),
    ):
        checkout.source(source, filename=f"{source}.tar.gz", checksum="8" * 128)
        checkout.write(
            f"alpine/aports/{package}/APKBUILD",
            f'pkgname={package}\npkgver=1\nsource="@source:{source}@"\n',
        )
    checkout.source("card_boot", filename="boot.tar.gz", checksum="7" * 128)

    def selected_target(_target: str, profile: str, *, build_type: str) -> dict[str, object]:
        card = profile == "microsd-uboot"
        return {
            "platform": "test-platform",
            "profile": None if profile == "default" else profile,
            "build_type": build_type,
            "rootfs": {
                "base_packages": ["fplinux-bash"],
                "packages": ["fplinux-card"] if card else [],
            },
            "bundle": {"packages": ["fplinux-bundle"]},
            "linux": {"root": {"kind": "external" if card else "initramfs"}},
            "uboot": {"kind": "full", "source": "uboot.lock.toml"} if card else {"kind": "none"},
            "loader_assets": [{"source_id": "loader"}],
        }

    monkeypatch.setattr(env_setup, "load_target", selected_target)
    selected = env_setup.target_setup_inputs("test-phone", host=host)
    keys = {item.key for item in selected}

    assert {
        "source:phone",
        "source:card",
        "source:debug",
        "source:bundle",
        "source:card_boot",
        "source:kernel",
        "source:support",
        "source:host",
        "source:loader",
        "source:alpine_target",
        "alpine:armv7:runtime-1-r0.apk",
    } <= keys
    assert "source:other" not in keys
    assert not any(key.startswith("npm:") for key in keys)
    assert ("source:linux_host_libusb" in keys) is (host == "linux")
    assert ("source:windows_driver_libwdi" in keys) is (host == "windows")
    assert len(keys) == len(selected)


def test_complete_inventory_covers_target_setup_for_both_platforms_and_hosts() -> None:
    complete, _context = dependency_selection(ROOT)
    complete_inputs = {item.key: item for item in complete}

    for target in ("nokia-ta1618", "xiaomi-qin-1s-plus"):
        for host in ("linux", "windows"):
            selected = env_setup.target_setup_inputs(target, host=host)
            assert all(complete_inputs.get(item.key) == item for item in selected)
    assert "source:aport_bluez_alsa_5_0_0_tar_gz" in complete_inputs
    assert "source:aport_sbc_2_2_tar_xz" in complete_inputs


def test_inventory_normalizes_target_from_selected_checkout(
    dependency_checkout: DependencyCheckout,
) -> None:
    checkout = dependency_checkout
    assert checkout.root != common.ROOT
    checkout.source("checkout_only", filename="checkout-only.tar.gz", checksum="9" * 128)
    checkout.write(
        "alpine/aports/fplinux-checkout-only/APKBUILD",
        'pkgname=fplinux-checkout-only\nsource="@source:checkout_only@"\n',
    )
    target = checkout.root / "targets/test-phone/target.toml"
    target.write_text(
        target.read_text().replace(
            'packages = ["fplinux-bash", "fplinux-libtsm"]',
            'packages = ["fplinux-checkout-only"]',
        )
    )

    inputs, context = dependency_selection(checkout.root)

    assert "source:checkout_only" in {item.key for item in inputs}
    producers = context["producers"]
    assert isinstance(producers, list)
    assert "fplinux-checkout-only" in producers


def test_selected_boot_asset_is_shared_by_build_and_complete_inventory(
    dependency_checkout: DependencyCheckout,
) -> None:
    checkout = dependency_checkout
    with (checkout.root / "sources.lock.toml").open("a") as sources:
        sources.write(
            '\n[replacement]\nversion = "1.0"\nname = "replacement.bin"\n'
            'url = "https://example.invalid/replacement.bin"\nalgorithm = "sha256"\n'
            f'checksum = "{"6" * 64}"\nlicense = "MIT"\n'
        )
    lock = checkout.root / "platforms/test-platform/loader/assets.lock.toml"
    lock.write_text('[fdl1]\nsource = "replacement"\npath = "loader.bin"\n')
    platform = common.load_toml(checkout.root / "platforms/test-platform/platform.toml")
    platform["host"]["runtime_tools"] = {"loader": "loader"}
    config: dict[str, Any] = {
        "platform": "test-platform",
        "profile": None,
        "rootfs": {"base_packages": [], "packages": []},
        "bundle": {"packages": []},
        "linux": {"root": {"kind": "initramfs"}},
        "device_data": {"groups": {}},
        "uboot": {"kind": "none"},
    }

    selected = build_source_inputs(checkout.root, platform, config)
    complete, context = dependency_selection(checkout.root)

    assert "source:replacement" in {item.key for item in selected}
    assert "source:replacement" in {item.key for item in complete}
    assert "source:loader" not in {item.key for item in selected}
    assets = context["assets"]
    assert isinstance(assets, dict)
    assert assets["test-phone"][0]["source_id"] == "replacement"


def test_runtime_source_selection_keeps_report_original_restorable_offline(
    dependency_checkout: DependencyCheckout,
) -> None:
    """Runtime source companions omit report originals while full snapshots preserve them."""
    checkout = dependency_checkout
    contents = b"report source original\n"
    checkout.source(
        "board_report", filename="report.tar.gz", checksum=hashlib.sha512(contents).hexdigest()
    )
    path = checkout.root / "platforms/test-platform/platform.toml"
    with path.open("a") as manifest:
        manifest.write(
            '\n[[host.tools]]\ntype = "make-archive"\nname = "report"\n'
            'source_lock = "board_report"\narchive_prefix = "report/"\n'
            'source_directory = "report"\nbinary = "report"\nlink = "static-libusb"\n'
            'members = [{path = "report.c", digest_key = "report"}]\n'
            "copies = []\npatches = []\nself_test = false\n"
        )
    platform = tomlkit.parse(path.read_text()).unwrap()
    config: dict[str, Any] = {
        "platform": "test-platform",
        "profile": None,
        "rootfs": {"base_packages": [], "packages": []},
        "bundle": {"packages": []},
        "linux": {"root": {"kind": "initramfs"}},
        "device_data": {"groups": {}},
        "uboot": {"kind": "none"},
        "loader_assets": [],
    }

    runtime_inputs = build_source_inputs(checkout.root, platform, config)
    complete_inputs, _context = dependency_selection(checkout.root)
    report = next(item for item in complete_inputs if item.key == "source:board_report")
    cache = checkout.root / ".cache"
    original = cache / report.destination
    original.parent.mkdir(parents=True)
    original.write_bytes(contents)
    restored = acquire_inputs([report], cache, offline=True)

    assert all(item.key != "source:board_report" for item in runtime_inputs)
    assert restored["source:board_report"].read_bytes() == contents


@pytest.mark.parametrize(
    "source_id", ["linux_host_libusb", "windows_host_llvm_mingw", "windows_driver_libwdi"]
)
def test_host_original_changes_snapshot_without_changing_environment(
    dependency_checkout: DependencyCheckout,
    source_id: str,
) -> None:
    environment = environment_inputs(dependency_checkout.root)
    inputs, context = dependency_selection(dependency_checkout.root)
    saved = {"inputs": [{"input": asdict(item)} for item in inputs], "context": context}
    path = dependency_checkout.root / "sources.lock.toml"
    document = tomlkit.parse(path.read_text())
    record = document[source_id]
    assert isinstance(record, tomlkit.items.Table)
    record["checksum"] = "9" * 64
    path.write_text(tomlkit.dumps(document))
    current_inputs, current_context = dependency_selection(dependency_checkout.root)
    with pytest.raises(SystemExit, match="does not match this checkout"):
        require_checkout(saved, current_inputs, current_context)
    assert environment_inputs(dependency_checkout.root) == environment


@pytest.mark.parametrize(
    ("package", "source_id", "filename"),
    [
        ("fplinux-ui", "face", "face.ttf"),
        ("fplinux-font-terminus", "terminus", "terminus.tar.gz"),
        ("fplinux-icons", "tabler", "tabler.tgz"),
    ],
)
def test_environment_and_package_share_one_native_original(
    dependency_checkout: DependencyCheckout,
    package: str,
    source_id: str,
    filename: str,
) -> None:
    dependency_checkout.source(source_id, filename=filename, checksum="8" * 128)
    dependency_checkout.write(
        f"alpine/aports/{package}/APKBUILD",
        f'pkgname={package}\npkgver=1\nsource="@source:{source_id}@"\n',
    )
    environment = environment_inputs(dependency_checkout.root)
    original = next(item for item in environment if item.key == f"source:{source_id}")
    assert original.algorithm == "sha512"
    assert original.checksum == "8" * 128
    assert original.sha256 is None
    assert original.destination == f"downloads/sources/{source_id}/{filename}"
    inputs, context = dependency_selection(dependency_checkout.root)
    assert sum(item.key == original.key for item in inputs) == 1
    producers = context["producers"]
    assert isinstance(producers, list)
    assert package not in producers
    target = dependency_checkout.root / "targets/test-phone/target.toml"
    target.write_text(
        target.read_text().replace(
            'packages = ["fplinux-bash", "fplinux-libtsm"]', f'packages = ["{package}"]'
        )
    )
    selected, context = dependency_selection(dependency_checkout.root)
    selected_producers = context["producers"]
    assert isinstance(selected_producers, list)
    assert package in selected_producers
    assert sum(item.key == original.key for item in selected) == 1


def test_debug_and_bundle_selection_retains_its_originals(
    dependency_checkout: DependencyCheckout,
) -> None:
    dependency_checkout.source("perf", filename="perf.tar.xz", checksum="7" * 128)
    dependency_checkout.source("bundle", filename="bundle.tar.gz", checksum="6" * 128)
    dependency_checkout.write(
        "alpine/aports/fplinux-debug-tools/APKBUILD",
        'pkgname=fplinux-debug-tools\nsource="@source:perf@"\n',
    )
    dependency_checkout.write(
        "alpine/aports/fplinux-bundle/APKBUILD",
        'pkgname=fplinux-bundle\nsource="@source:bundle@"\n',
    )
    target = dependency_checkout.root / "targets/test-phone/target.toml"
    target.write_text(
        target.read_text().replace(
            "[bundle]\npackages = []",
            '[bundle]\npackages = ["fplinux-bundle"]',
        )
    )
    inputs, context = dependency_selection(dependency_checkout.root)
    assert {"source:perf", "source:bundle"} <= {item.key for item in inputs}
    producers = context["producers"]
    assert isinstance(producers, list)
    assert "fplinux-debug-tools" in producers
    assert "fplinux-bundle" in producers


def test_quality_projection_tracks_original_and_selected_member_pins(
    dependency_checkout: DependencyCheckout,
) -> None:
    original = next(
        item
        for item in environment_inputs(dependency_checkout.root)
        if item.key == "source:spreadtrum_flash"
    )
    assert original.url == "https://example.invalid/spreadtrum-flash.tar.gz"
    assert original.sha256 == "a" * 64
    inputs, context = dependency_selection(dependency_checkout.root)
    saved = {"inputs": [{"input": asdict(item)} for item in inputs], "context": context}
    path = dependency_checkout.root / "sources.lock.toml"
    path.write_text(
        path.read_text().replace(
            'makefile_sha256 = "' + "b" * 64,
            'makefile_sha256 = "' + "e" * 64,
        )
    )
    current_inputs, current_context = dependency_selection(dependency_checkout.root)
    assert current_inputs == inputs
    with pytest.raises(SystemExit, match="does not match this checkout"):
        require_checkout(saved, current_inputs, current_context)


def test_source_built_loader_inventory_selects_its_three_originals(
    dependency_checkout: DependencyCheckout,
) -> None:
    platform = dependency_checkout.root / "platforms/test-platform/platform.toml"
    platform.write_text(platform.read_text().replace('backend = "ums9117"', 'backend = "sc9820e"'))
    with (dependency_checkout.root / "sources.lock.toml").open("ab") as stream:
        stream.write(
            (
                Path(__file__).parents[2] / "fixtures/sc9820e-manifest/sources.lock.toml"
            ).read_bytes()
        )
    target = dependency_checkout.root / "targets/test-phone/target.toml"
    with target.open("a") as stream:
        stream.write(
            '\n[loader.build]\nfdl1_source="chipram"\nfdl2_source="u_boot"\nsml_source="trusted_firmware"\n'
        )
    inputs, context = dependency_selection(dependency_checkout.root)
    records = {item.key: item for item in inputs}
    assert records["source:chipram"].url == "https://example.invalid/chipram.tar.gz"
    assert records["source:u_boot"].sha256 == "e" * 64
    assert (
        records["source:trusted_firmware"].destination
        == "downloads/sources/trusted_firmware/trusted_firmware.tar.gz"
    )
    assert "source:loader" not in records
    assets = context["assets"]
    assert isinstance(assets, dict)
    assert {record["role"] for record in assets["test-phone"]} == {"fdl1", "fdl2", "sml"}


def test_unrelated_source_and_presentation_preserve_selection(
    dependency_checkout: DependencyCheckout,
) -> None:
    inputs, before = dependency_selection(dependency_checkout.root)
    dependency_checkout.source("unused", filename="unused.tar.gz", checksum="9" * 128)
    path = dependency_checkout.root / "alpine/aports/fplinux-base/APKBUILD"
    path.write_text("# Maintainer comment\n" + path.read_text())
    dependency_checkout.write("platforms/test-platform/linux/driver.c", "int changed;\n")
    current_inputs, after = dependency_selection(dependency_checkout.root)
    assert current_inputs == inputs
    assert after == before


def test_provider_and_local_source_order_remain_semantic_inputs(
    dependency_checkout: DependencyCheckout,
) -> None:
    path = dependency_checkout.root / "alpine/aports/fplinux-base/APKBUILD"
    path.write_text(path.read_text() + 'provides="virtual=1"\nsource="first.patch second.patch"\n')
    _, before = dependency_selection(dependency_checkout.root)
    path.write_text(path.read_text().replace("virtual=1", "virtual=2"))
    _, after = dependency_selection(dependency_checkout.root)
    assert before != after
    path.write_text(
        path.read_text().replace("first.patch second.patch", "second.patch first.patch")
    )
    _, reordered = dependency_selection(dependency_checkout.root)
    assert reordered != after


def test_environment_inventory_does_not_require_targets(
    dependency_checkout: DependencyCheckout,
) -> None:
    (dependency_checkout.root / "targets/test-phone/target.toml").unlink()
    records = {item.key: item for item in environment_inputs(dependency_checkout.root)}
    assert records["environment:tool"].size == 12
    assert records["source:tool_source"].url == "https://example.invalid/tool-2.0.tar.gz"
    assert records["npm:node_modules/tool"].checksum == "11" * 64


@pytest.mark.parametrize(
    "source",
    [
        "https://example.invalid/unpinned.tar.gz",
        "$(printf https://example.invalid/source)",
        "@source:missing@",
    ],
)
def test_unowned_external_source_cannot_claim_complete_inventory(
    dependency_checkout: DependencyCheckout,
    source: str,
) -> None:
    dependency_checkout.write(
        "alpine/aports/fplinux-libtsm/APKBUILD",
        f'pkgname=fplinux-libtsm\nsource="{source}"\n',
    )
    with pytest.raises(
        SystemExit,
        match=r"source references|command substitution|source lock entry is missing",
    ):
        dependency_selection(dependency_checkout.root)


def test_bundled_npm_inputs_use_the_exact_parent_archive() -> None:
    context, inputs = npm_declarations(
        _FIXTURES / "bundled-package-lock.json",
        key_prefix="npm",
        cache_directory="downloads/npm",
        purpose="npm-package",
    )
    assert len(inputs) == 1
    assert inputs[0].key == "npm:node_modules/tool"
    assert inputs[0].url == "https://example.invalid/tool-1.0.0.tgz"
    assert inputs[0].sha256 == "11" * 32
    packages = context["packages"]
    assert isinstance(packages, dict)
    assert packages["node_modules/tool/node_modules/parser"] == {
        "version": "2.0.0",
        "inBundle": True,
        "dependencies": {"helper": "3.0.0"},
    }
    assert packages["node_modules/tool/node_modules/parser/node_modules/helper"] == {
        "version": "3.0.0",
        "inBundle": True,
    }


@pytest.mark.parametrize("bundled", [False, True], ids=["missing-pin", "orphan-bundle"])
def test_unpinned_npm_package_has_no_saved_original(tmp_path: Path, *, bundled: bool) -> None:
    path = tmp_path / "package-lock.json"
    path.write_text(
        json.dumps(
            {
                "packages": {"node_modules/other": {"version": "1", "inBundle": bundled}},
            }
        )
    )
    with pytest.raises(SystemExit, match=r"no exact .*registry input"):
        npm_declarations(
            path,
            key_prefix="npm",
            cache_directory="downloads/npm",
            purpose="npm-package",
        )


def test_input_record_rejects_unpinned_bytes_and_escaping_destinations() -> None:
    with pytest.raises(SystemExit, match="exact SHA-256 or SHA-512"):
        DependencyInput(
            "test", "https://example.invalid/file", None, None, "downloads/file", "test"
        )
    with pytest.raises(SystemExit, match="normalized relative path"):
        DependencyInput(
            "test",
            "https://example.invalid/file",
            "a" * 64,
            None,
            "downloads/../file",
            "test",
        )
