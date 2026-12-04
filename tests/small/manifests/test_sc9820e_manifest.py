# SPDX-License-Identifier: GPL-2.0-only
"""Host checks of the SC9820E manifest consumed by RAM builds and local loaders."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest
from fplinux_cli import common
from fplinux_cli.build.kernel.prepare import generated_linux_files
from fplinux_cli.build.storage.layout import root_bootargs_dtsi
from fplinux_cli.manifests.linux import discover_linux_targets
from fplinux_cli.manifests.paths import discover_platforms, discover_profiles
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.targets import load_target

from tests import ROOT

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture
def sc_checkout(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    """Own the minimal platform, board and both supported shared profile declarations."""
    for relative, source in (
        ("platforms/sc9820e/platform.toml", "tests/fixtures/sc9820e-manifest/platform.toml"),
        ("platforms/sc9820e/build/manifest.py", "platforms/sc9820e/build/manifest.py"),
        ("platforms/sc9820e/build/linux.py", "platforms/sc9820e/build/linux.py"),
        ("targets/phone/target.toml", "tests/fixtures/sc9820e-manifest/target.toml"),
        ("profiles/default/profile.toml", "profiles/default/profile.toml"),
        ("profiles/microsd-uboot/profile.toml", "profiles/microsd-uboot/profile.toml"),
    ):
        destination = tmp_path / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes((ROOT / source).read_bytes())
    (tmp_path / "platforms/sc9820e/linux/overlay").mkdir(parents=True)
    (tmp_path / "targets/phone/linux/overlay").mkdir(parents=True)
    (tmp_path / "targets/phone/loader").mkdir()
    monkeypatch.setattr(common, "ROOT", tmp_path)
    return tmp_path


@pytest.mark.usefixtures("sc_checkout")
def test_sc_ram_manifest_selects_source_loaders_and_runtime_asset_roles() -> None:
    """The RAM manifest selects source loaders and their three runtime asset roles."""
    platform = load_platform("sc9820e")
    config = load_target("phone")

    assert platform["bootstrap"]["backend"] == "sc9820e"
    assert platform["bootstrap"]["toolchain"] == "arm-none-eabi"
    assert "uboot" not in platform
    assert config["bootstrap"] == {
        "backend": "sc9820e",
        "kind": "linux",
        "source": "targets/phone/bootstrap",
        "image": "ramboot.bin",
        "map": "ramboot.map",
        "record_prefix": "EXAMPLE_PHONE",
        "toolchain": "arm-none-eabi",
        "initramfs_delivery": "external",
        "layout": {
            "entry_load": 0x80002060,
            "entry_limit": 0x80004000,
            "kernel_load": 0x80008000,
            "kernel_stage": 0x81008000,
            "kernel_stage_limit": 0x82000000,
            "fdt_load": 0x85400000,
            "initramfs_load": 0x85500000,
            "stack": 0x9FFEFF50,
        },
        "load_address": 0x80002060,
        "payload_limit": 0x80004000,
    }
    assert config["loader_assets"] == []
    assert config["device_data"] == {"groups": {}}
    assert config["runtime"]["fdl1_load_address"] == 0x5000
    assert config["runtime"]["assets"] == {
        "fdl1": "assets/fdl1.bin",
        "fdl2": "assets/fdl2.bin",
        "sml": "assets/sml.bin",
    }
    assert config["runtime"]["adapter"] == {
        "handoff_wait_seconds": 60,
        "usb_release_wait_seconds": 10,
        "session_name": "example-phone-linux",
        "boot_instructions": "Power off and connect.",
        "loader": {
            "fdl1_load": 0x5000,
            "sml_load": 0x8E000000,
            "fdl2_load": 0x9EFFFE00,
            "stack_guard_start": 0x808E0000,
            "stack_guard_end": 0x808F0000,
        },
    }
    assert config["loader"]["build"] == {
        "source": "loader",
        "fdl1_source": "chipram",
        "fdl2_source": "u_boot",
        "sml_source": "trusted_firmware",
    }


def test_sc_system_card_manifest_selects_fdl2_fit_and_ext4_bootargs(
    sc_checkout: Path,
) -> None:
    """Check the external root declaration, its boot arguments and the loader selection."""
    manifest = sc_checkout / "targets/phone/target.toml"
    original = manifest.read_text(encoding="utf-8")
    manifest.write_text(original + "\n[microsd]\n", encoding="utf-8")
    ram = load_target("phone")
    card = load_target("phone", "microsd-uboot")

    assert discover_profiles("phone") == ("default", "microsd-uboot")
    assert card["linux"]["root"] == {
        "kind": "external",
        "filesystem": "ext4",
        "wait_seconds": 10,
        "partuuid": "46504c58-02",
    }
    assert card["bootstrap"]["kind"] == "uboot-fdl2"
    assert card["bootstrap"]["initramfs_delivery"] == "none"
    assert card["bootstrap"]["layout"] == ram["bootstrap"]["layout"]
    assert card["runtime"] == {
        **ram["runtime"],
        "adapter": {
            **ram["runtime"]["adapter"],
            "usb_release_wait_seconds": 180,
            "handoff_wait_seconds": 180,
        },
    }
    assert card["device_data"] == {"groups": {}}
    assert card["uboot"] == {"kind": "fdl2"}
    assert card["fit"] == {
        "kind": "sha256",
        "filename": "FPLINUX.ITB",
        "kernel_compression": "gzip",
        "kernel_load": 0x80008000,
        "kernel_entry": 0x80008000,
        "fdt_load": 0x85400000,
    }
    assert card["layout"] == {
        "fit_load": 0x83000000,
        "fit_size": 12 * 1024 * 1024,
        "kernel_load": 0x80008000,
        "kernel_entry": 0x80008000,
        "kernel_stage": 0x81008000,
        "kernel_size": 0x00FF8000,
        "fdt_load": 0x85400000,
        "fdt_size": 0x40000,
        "fdt_pad": 0x1000,
        "dma_load": 0x85480000,
        "session_load": 0x854C0000,
        "initramfs_load": 0x85500000,
        "initramfs_size": 8 * 1024 * 1024,
    }
    assert card["image"]["kind"] == "ext4-root"
    assert card["image"]["size"] == 64 * 1024 * 1024
    bootargs = root_bootargs_dtsi(card["linux"]["root"])
    assert b"root=PARTUUID=46504c58-02 rootfstype=ext4 rootwait=10 rw init=/sbin/init" in bootargs
    assert b"linux,initrd-" not in bootargs
    assert b"rdinit=" not in bootargs
    with pytest.raises(SystemExit, match="unknown profile: microsd-root"):
        load_target("phone", "microsd-root")


@pytest.mark.usefixtures("sc_checkout")
def test_sc_target_without_microsd_inputs_refuses_the_external_root_profile() -> None:
    """A removable-media profile cannot borrow another board's capability declaration."""
    assert discover_profiles("phone") == ("default",)
    with pytest.raises(SystemExit, match="does not support profile microsd-uboot"):
        load_target("phone", "microsd-uboot")


def test_discovered_platform_owns_target_ram_and_card_normalization(sc_checkout: Path) -> None:
    """Dispatch by the declared platform even when its backend is a different identifier."""
    source = sc_checkout / "platforms/sc9820e/platform.toml"
    platform = sc_checkout / "platforms/example"
    (platform / "linux/overlay").mkdir(parents=True)
    (platform / "build").mkdir()
    (platform / "platform.toml").write_text(
        source.read_text(encoding="utf-8")
        .replace("platforms/sc9820e/", "platforms/example/")
        .replace(
            'backend = "sc9820e"', 'backend = "board-loader"\nloader_source = "example/boot"'
        ),
        encoding="utf-8",
    )
    (platform / "build/manifest.py").write_bytes(
        (ROOT / "tests/fixtures/platform-manifest/platform_manifest.py").read_bytes()
    )
    board = sc_checkout / "targets/phone/target.toml"
    board.write_text(
        board.read_text(encoding="utf-8").replace('platform = "sc9820e"', 'platform = "example"')
        + "\n[microsd]\n",
        encoding="utf-8",
    )

    assert "example" in discover_platforms()
    ram = load_target("phone")
    card = load_target("phone", "microsd-uboot")

    assert ram["bootstrap"]["backend"] == "board-loader"
    assert ram["bootstrap"]["source"] == "example/boot"
    assert ram["runtime"]["adapter"]["session_name"] == "example-phone-linux-example"
    assert ram["runtime"]["assets"] == {"fdl1": "assets/example-ram.bin"}
    assert card["bootstrap"]["kind"] == "example-card"
    assert card["fit"]["kernel_entry"] == 0x80002060
    assert card["runtime"]["assets"] == {"fdl1": "assets/example-card.bin"}


@pytest.mark.parametrize(
    ("value", "replacement", "message"),
    [
        ("fit_load = 0x83000000", "fit_load = 0x81f00000", "ranges must be ordered"),
        ("fit_size = 0x00c00000", "fit_size = 0x02500000", "ranges must be ordered"),
        ("dma_load = 0x85480000", "dma_load = 0x85400000", "ranges must be ordered"),
        ("fdt_pad = 0x00001000", "fdt_pad = 0x00040000", "padding must fit"),
    ],
    ids=("fit-overlaps-staging", "fit-overlaps-fdt", "dma-overlaps-fdt", "pad-exhausts-fdt"),
)
def test_sc_system_card_rejects_overlapping_arenas(
    sc_checkout: Path, value: str, replacement: str, message: str
) -> None:
    target = sc_checkout / "targets/phone/target.toml"
    target.write_bytes(target.read_bytes() + b"\n[microsd]\n")
    platform = sc_checkout / "platforms/sc9820e/platform.toml"
    platform.write_text(platform.read_text().replace(value, replacement))

    assert load_target("phone")["bootstrap"]["kind"] == "linux"
    with pytest.raises(SystemExit, match=message):
        load_target("phone", "microsd-uboot")


def test_read_only_emmc_declaration_selects_a_whole_card_and_its_storage_policy(
    sc_checkout: Path,
) -> None:
    assert "emmc" in load_target("phone")["linux"]["forbidden_dtb_markers"]
    manifest = sc_checkout / "targets/phone/target.toml"
    declaration = (ROOT / "tests/fixtures/sc9820e-manifest/emmc.toml").read_text()
    manifest.write_text(manifest.read_text() + "\n" + declaration)

    config = load_target("phone")

    assert config["emmc"] == {
        "raw_device": "/dev/mmcblk1",
        "files": [
            {"name": "audio.conf", "locations": [["system", "/etc/audio.conf"]], "max_bytes": 32}
        ],
    }
    assert "emmc" not in config["linux"]["forbidden_dtb_markers"]
    assert "mtd" in config["linux"]["forbidden_dtb_markers"]
    assert "CONFIG_MTD=y" in config["linux"]["forbidden_config"]


@pytest.mark.parametrize("device", ["/dev/mmcblk1p1", "/dev/sda", "mmcblk1"])
def test_emmc_source_rejects_a_partition_or_unrelated_device(
    sc_checkout: Path, device: str
) -> None:
    manifest = sc_checkout / "targets/phone/target.toml"
    declaration = (ROOT / "tests/fixtures/sc9820e-manifest/emmc.toml").read_text()
    manifest.write_text(manifest.read_text() + "\n" + declaration.replace("/dev/mmcblk1", device))

    with pytest.raises(SystemExit, match="complete MMC block device"):
        load_target("phone")


@pytest.mark.parametrize(
    ("original", "replacement", "message"),
    [
        ('backend = "sc9820e"', "", "platform bootstrap must contain exactly"),
        ('backend = "sc9820e"', 'backend = "unknown"', "backend must be sc9820e"),
        (
            'toolchain = "arm-none-eabi"',
            'toolchain = "arm-none-eabi"\nlto = 0',
            "platform bootstrap must contain exactly",
        ),
        (
            "[runtime.adapter]",
            "[runtime]\nfdl1_load_address = 0x5000\n\n[runtime.adapter]",
            "platform runtime must contain exactly",
        ),
    ],
    ids=("missing-backend", "unknown-backend", "ums-build-setting", "board-address-in-platform"),
)
def test_sc_platform_requires_its_exact_backend_contract(
    sc_checkout: Path, original: str, replacement: str, message: str
) -> None:
    """The selected platform rejects settings owned by a different loader or by the board."""
    manifest = sc_checkout / "platforms/sc9820e/platform.toml"
    manifest.write_text(
        manifest.read_text(encoding="utf-8").replace(original, replacement), encoding="utf-8"
    )
    with pytest.raises(SystemExit, match=message):
        load_platform("sc9820e")


@pytest.mark.parametrize(
    ("original", "replacement", "message"),
    [
        ("entry_limit = 0x80004000", "entry_limit = 0x80009000", "ranges must be ordered"),
        ("kernel_stage = 0x81008000", "kernel_stage = 0x80008000", "ranges must be ordered"),
        (
            "kernel_stage_limit = 0x82000000",
            "kernel_stage_limit = 0x81000000",
            "ranges must be ordered",
        ),
        (
            "stack_guard_start = 0x808e0000",
            "stack_guard_start = 0x808f0000",
            "stack guard must have increasing bounds",
        ),
        (
            "stack_guard_start = 0x808e0000",
            "stack_guard_start = 0x70000000",
            "stack guard must fit inside Linux memory",
        ),
        ("stack = 0x9ffeff50", "stack = 0xa0000000", "ranges must be ordered"),
        ('source = "loader"', 'source = "../loader"', "must be a normalized relative path"),
        ('fdl1_source = "chipram"', 'fdl1_source = "../chipram"', "normalized relative path"),
        ("[adapter]\n", "[adapter]\nexec_distance = 0\n", "target adapter must contain exactly"),
        (
            'source = "loader"',
            'source = "missing"',
            "regular source directory",
        ),
    ],
    ids=(
        "entry-overlap",
        "unstaged-kernel",
        "empty-staging-arena",
        "empty-stack-guard",
        "stack-guard-outside-ram",
        "stack-outside-ram",
        "escaping-source",
        "escaping-source-lock",
        "ums-adapter",
        "missing-source-directory",
    ),
)
def test_sc_target_rejects_unloadable_layout_or_loader_records(
    sc_checkout: Path, original: str, replacement: str, message: str
) -> None:
    """Invalid RAM arenas and source selection fail before any builder or loader runs."""
    manifest = sc_checkout / "targets/phone/target.toml"
    manifest.write_text(
        manifest.read_text(encoding="utf-8").replace(original, replacement), encoding="utf-8"
    )
    with pytest.raises(SystemExit, match=message):
        load_target("phone")


def test_sc_linux_discovery_keeps_native_identity_and_default_audio_policy(
    sc_checkout: Path,
) -> None:
    """The shared source consumer discovers SC inputs without opening the full loader contract."""
    sources = {
        "linux": {
            "version": "test",
            "name": "linux-test.tar.xz",
            "url": "https://example.invalid/linux-test.tar.xz",
            "algorithm": "sha256",
            "checksum": "a" * 64,
        }
    }
    targets = discover_linux_targets(sc_checkout, sources, "a" * 64, platform="sc9820e")

    assert len(targets) == 1
    assert targets[0].config["identity"]["compatible"] == "example,phone"
    assert targets[0].platform["linux"]["arch"] == "arm"
    assert targets[0].platform["linux"]["platform_identity_header"] == (
        "arch/arm/mach-sc9820e/fplinux-platform-identity.h"
    )
    assert targets[0].config["audio_policy"] == {
        "headfree_headphones_only": False,
        "outputs": [],
        "speaker_from_headphones": False,
        "speaker_vibration": False,
    }

    generated = generated_linux_files(targets[0].name, targets[0].config, targets[0].platform)

    assert not any(name.endswith("-audio-policy.dtsi") for name in generated)
    assert (
        b'compatible = "example,phone", "sprd,sc9820e";'
        in generated["arch/arm/boot/dts/unisoc/fplinux-phone-identity.dtsi"]
    )


def test_sc_target_rejects_noncanonical_dt_ownership_paths(sc_checkout: Path) -> None:
    """Board-owned requirements use the same validated exact-path contract as the platform."""
    manifest = sc_checkout / "targets/phone/target.toml"
    manifest.write_text(
        manifest.read_text(encoding="utf-8").replace(
            "[linux]\n",
            '[linux]\ndt_config_checks = [{path="/soc/../amplifier", '
            'compatible="example,amplifier", config="CONFIG_AMPLIFIER"}]\n',
        ),
        encoding="utf-8",
    )

    with pytest.raises(SystemExit, match=r"target linux dt_config_checks.*canonical absolute"):
        load_target("phone")


def test_ums_audio_policy_still_generates_the_declared_speaker_topology() -> None:
    """The existing UMS audio consumer keeps its generated vibration setting."""
    config = load_target("inoi-240-modern-4g")
    platform = load_platform("ums9117")

    generated = generated_linux_files("inoi-240-modern-4g", config, platform)
    expected = (
        # REUSE-IgnoreStart
        b"// SPDX-License-Identifier: GPL-2.0-only\n&audio {\n"
        b"\tfplinux,audio-outputs = <3>;\n\tfplinux,speaker-vibration;\n};\n"
        # REUSE-IgnoreEnd
    )

    assert (
        generated["arch/arm/boot/dts/unisoc/fplinux-inoi-240-modern-4g-audio-policy.dtsi"]
        == expected
    )


def test_konrow_audio_policy_generates_headphone_output_only() -> None:
    config = load_target("konrow-senior-280-plus")
    generated = generated_linux_files("konrow-senior-280-plus", config, load_platform("ums9117"))
    policy = generated["arch/arm/boot/dts/unisoc/fplinux-konrow-senior-280-plus-audio-policy.dtsi"]
    assert b"fplinux,audio-outputs = <1>;" in policy
    assert b"fplinux,speaker-vibration" not in policy


@pytest.mark.parametrize("profile", ["default", "microsd-uboot"])
def test_named_original_manifest_preserves_its_preparer_and_payload_across_root_profiles(
    sc_checkout: Path, profile: str
) -> None:
    """Both root profiles retain the same originals boundary and declared radio payload."""
    manifest = sc_checkout / "targets/phone/target.toml"
    declaration = (ROOT / "tests/fixtures/original-files/device-data.toml").read_bytes()
    manifest.write_bytes(manifest.read_bytes() + b"\n" + declaration + b"\n[microsd]\n")

    config = load_target("phone", profile)

    assert config["device_data"]["originals_parser"] == "originals_parser.py"
    assert "parser" not in config["device_data"]
    assert config["device_data"]["groups"]["wcn-firmware"][0] == {
        "source": "wcnmodem.bin",
        "destination": "wcnmodem.bin",
        "size": 3,
    }
    assert "nand" not in config


@pytest.mark.parametrize(
    ("source_declaration", "message"),
    [
        ("", "requires one parser"),
        (
            'parser = "nand.py"\noriginals_parser = "originals.py"',
            "requires one parser",
        ),
        ('originals_parser = "originals.txt"', "originals_parser must be a Python filename"),
        ('originals_parser = "../originals.py"', "normalized relative path"),
    ],
    ids=["missing-parser", "both-parsers", "non-python-parser", "escaping-parser"],
)
def test_named_original_manifest_rejects_ambiguous_or_invalid_source_selection(
    sc_checkout: Path, source_declaration: str, message: str
) -> None:
    """Each target selects one source boundary and a safe Python source filename."""
    manifest = sc_checkout / "targets/phone/target.toml"
    declaration = (ROOT / "tests/fixtures/original-files/device-data.toml").read_text()
    declaration = declaration.replace(
        'originals_parser = "originals_parser.py"', source_declaration
    )
    manifest.write_text(manifest.read_text() + "\n" + declaration, encoding="utf-8")

    with pytest.raises(SystemExit, match=message):
        load_target("phone")
