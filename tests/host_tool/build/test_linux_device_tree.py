# SPDX-License-Identifier: GPL-2.0-only
"""Compile DT projections with host tools and controlled external inputs."""

from __future__ import annotations

import shutil
import tempfile
from pathlib import Path
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli import common
from fplinux_cli.build.device_tree import (
    DeviceTreeError,
    exact_path_properties,
    parse_nul_string,
    parse_nul_string_list,
    verify_dtb_kconfig,
    verify_root_bootargs,
    write_boot_dtb,
)
from fplinux_cli.build.identity import (
    linux_identity_dtsi,
    linux_identity_dtsi_name,
    linux_machine_binding,
    linux_machine_binding_path,
)
from fplinux_cli.build.kernel.prepare import generated_linux_files, integration_inputs
from fplinux_cli.build.kernel.state import write_profile_root
from fplinux_cli.build.sources import copy_steps
from fplinux_cli.cli import target_new
from fplinux_cli.manifests import platforms, targets
from fplinux_cli.manifests.display import load_display
from fplinux_cli.manifests.linux import discover_linux_targets
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path

from tests import ROOT
from tests.fdt import binary_tree
from tests.fixtures import linux_inputs
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator

TREE_FIXTURES = ROOT / "tests/host_tool/build/fixtures/linux-device-tree"
verify_profile_dtb_layout = load_platform_module(
    platform_module_path(ROOT, "ums9117", "board_dtb")
).verify_profile_dtb_layout


@pytest.mark.parametrize(
    ("target_name", "profile", "external_root"),
    [
        pytest.param("itel-neo-r60-plus", None, False, id="ums9117-ram"),
        pytest.param("itel-neo-r60-plus", "microsd-uboot", True, id="ums9117-card"),
    ],
)
def test_profile_boot_dtb_preserves_board_arguments(
    tmp_path: Path, target_name: str, profile: str | None, *, external_root: bool
) -> None:
    """Preserve board arguments and retain initrd markers only for a RAM root."""
    board_dtb = tmp_path / "base" / "itel.dtb"
    board_dtb.parent.mkdir()
    board_args = b"clk_ignore_unused regulator_ignore_unused\0"
    board_dtb.write_bytes(
        binary_tree(
            [],
            [
                (
                    "chosen",
                    [
                        ("bootargs", board_args),
                        ("linux,initrd-start", bytes.fromhex("e5e5e5e5")),
                        ("linux,initrd-end", bytes.fromhex("f6f6f6f6")),
                    ],
                    [],
                )
            ],
        )
    )
    target = targets.load_target(target_name, profile)
    # Exercise DTB stamping with fdtput independently of Kbuild.
    dtb = write_boot_dtb(board_dtb, tmp_path, target, "a" * 64)
    verify_root_bootargs(dtb, target["linux"]["root"])

    chosen = exact_path_properties(dtb, "/chosen")["/chosen"]
    bootargs = parse_nul_string(chosen["bootargs"], "bootargs").split()
    if not external_root:
        assert bootargs.count("rdinit=/init") == 1
        assert chosen["linux,initrd-start"] == bytes.fromhex("e5e5e5e5")
        assert chosen["linux,initrd-end"] == bytes.fromhex("f6f6f6f6")
    else:
        assert bootargs.count("root=PARTUUID=46504c58-02") == 1
        assert "rdinit=/init" not in bootargs
        assert "linux,initrd-start" not in chosen
        assert "linux,initrd-end" not in chosen
    assert "clk_ignore_unused" in bootargs
    assert "regulator_ignore_unused" in bootargs


@pytest.mark.parametrize(
    ("field", "property_name"),
    [
        ("speaker_vibration", "fplinux,speaker-vibration"),
        ("speaker_from_headphones", "fplinux,headphone-fed-speaker"),
        ("headfree_headphones_only", "fplinux,headfree-headphones-only"),
    ],
)
def test_compiled_audio_policy_contains_only_the_selected_topology_property(
    tmp_path: Path, field: str, property_name: str
) -> None:
    """Each policy choice becomes the expected boolean property in a minimal audio node."""
    policy = {
        "speaker_vibration": False,
        "speaker_from_headphones": False,
        "headfree_headphones_only": False,
        "outputs": ["headphones", "speaker"],
    }
    policy[field] = True
    target = targets.load_target("nokia-ta1618")
    target["audio_policy"] = policy
    generated = generated_linux_files("nokia-ta1618", target, platforms.load_platform("ums9117"))
    audio_path = "arch/arm/boot/dts/unisoc/fplinux-nokia-ta1618-audio-policy.dtsi"
    (tmp_path / "audio-policy.dtsi").write_bytes(generated[audio_path])
    source = tmp_path / "audio.dts"
    source.write_bytes((TREE_FIXTURES / "audio.dts.fixture").read_bytes())
    dtb = tmp_path / "audio.dtb"
    run_process(
        ["dtc", "-I", "dts", "-O", "dtb", "-i", str(tmp_path), "-o", str(dtb), str(source)],
        name="compile generated audio topology",
        timeout=15,
        check=True,
    )
    assert exact_path_properties(dtb, "/audio")["/audio"] == {
        "fplinux,audio-outputs": bytes.fromhex("00000003"),
        property_name: b"",
    }


@pytest.fixture
def dt_config_checkout(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    """Own two board manifests, with amplifier wiring declared by only one board."""
    for relative, source in (
        ("platforms/sc9820e/platform.toml", "tests/fixtures/sc9820e-manifest/platform.toml"),
        ("platforms/sc9820e/build/manifest.py", "platforms/sc9820e/build/manifest.py"),
        ("targets/phone/target.toml", "tests/fixtures/sc9820e-manifest/target.toml"),
        ("targets/other/target.toml", "tests/fixtures/sc9820e-manifest/target.toml"),
        ("profiles/default/profile.toml", "profiles/default/profile.toml"),
    ):
        destination = tmp_path / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes((ROOT / source).read_bytes())
    (tmp_path / "platforms/sc9820e/linux/overlay").mkdir(parents=True)
    for target in ("phone", "other"):
        (tmp_path / f"targets/{target}/linux/overlay").mkdir(parents=True)
        (tmp_path / f"targets/{target}/loader").mkdir()
    platform = tmp_path / "platforms/sc9820e/platform.toml"
    platform.write_text(
        platform.read_text(encoding="utf-8").replace(
            "dt_config_checks = []",
            'dt_config_checks = [{path="/controller", compatible="example,controller", '
            'config="CONFIG_CONTROLLER"}]',
        ),
        encoding="utf-8",
    )
    board = tmp_path / "targets/phone/target.toml"
    board.write_text(
        board.read_text(encoding="utf-8").replace(
            "[linux]\n",
            '[linux]\ndt_config_checks = [{path="/controller/amplifier", '
            'compatible="example,amplifier", config="CONFIG_AMPLIFIER"}]\n',
        ),
        encoding="utf-8",
    )
    monkeypatch.setattr(common, "ROOT", tmp_path)
    return tmp_path


@pytest.mark.parametrize(
    ("target", "missing_symbol", "expected_error"),
    [
        (
            "phone",
            "CONFIG_AMPLIFIER",
            (
                "enabled DTB node /controller/amplifier compatible example,amplifier "
                "requires CONFIG_AMPLIFIER=y"
            ),
        ),
        (
            "phone",
            "CONFIG_CONTROLLER",
            (
                "enabled DTB node /controller compatible example,controller "
                "requires CONFIG_CONTROLLER=y"
            ),
        ),
        ("other", "CONFIG_AMPLIFIER", None),
        (
            "other",
            "CONFIG_CONTROLLER",
            (
                "enabled DTB node /controller compatible example,controller "
                "requires CONFIG_CONTROLLER=y"
            ),
        ),
    ],
)
def test_compiled_dt_requires_platform_and_selected_board_config_owners(
    dt_config_checkout: Path, target: str, missing_symbol: str, expected_error: str | None
) -> None:
    """The board requirement rejects a missing driver without spreading to a sibling board."""
    dtb = dt_config_checkout / "owners.dtb"
    run_process(
        [
            "dtc",
            "-I",
            "dts",
            "-O",
            "dtb",
            "-o",
            str(dtb),
            str(TREE_FIXTURES / "config-owners.dts.fixture"),
        ],
        name="compile platform and board config owners",
        timeout=15,
        check=True,
    )
    checks = targets.load_target(target)["linux"]["dt_config_checks"]
    config = {"CONFIG_CONTROLLER": "y", "CONFIG_AMPLIFIER": "y"}
    verify_dtb_kconfig(dtb, config, checks)

    del config[missing_symbol]

    if expected_error is None:
        verify_dtb_kconfig(dtb, config, checks)
    else:
        with pytest.raises(DeviceTreeError) as failure:
            verify_dtb_kconfig(dtb, config, checks)
        assert str(failure.value) == expected_error


def _write_peripheral_binding_stubs(include: Path) -> None:
    """Supply symbols for CPP and DTC without validating peripheral configuration."""
    event_codes = {
        "KEY_NUMERIC_0": 0x200,
        "KEY_NUMERIC_1": 0x201,
        "KEY_NUMERIC_2": 0x202,
        "KEY_NUMERIC_3": 0x203,
        "KEY_NUMERIC_4": 0x204,
        "KEY_NUMERIC_5": 0x205,
        "KEY_NUMERIC_6": 0x206,
        "KEY_NUMERIC_7": 0x207,
        "KEY_NUMERIC_8": 0x208,
        "KEY_NUMERIC_9": 0x209,
        "KEY_NUMERIC_STAR": 0x20A,
        "KEY_NUMERIC_POUND": 0x20B,
        "KEY_UP": 103,
        "KEY_DOWN": 108,
        "KEY_LEFT": 105,
        "KEY_RIGHT": 106,
        "KEY_OK": 0x160,
        "KEY_F13": 183,
        "KEY_F14": 184,
        "KEY_PICKUP_PHONE": 0x1BD,
        "KEY_POWER": 116,
        "KEY_0": 11,
        "KEY_1": 2,
        "KEY_2": 3,
        "KEY_3": 4,
        "KEY_4": 5,
        "KEY_5": 6,
        "KEY_6": 7,
        "KEY_7": 8,
        "KEY_8": 9,
        "KEY_9": 10,
        "KEY_PHONE": 169,
        "KEY_ENTER": 28,
        "KEY_MENU": 139,
        "KEY_BACK": 158,
        "KEY_UNKNOWN": 240,
        "KEY_VOLUMEDOWN": 114,
        "KEY_VOLUMEUP": 115,
        "KEY_CAMERA": 212,
    }
    bindings = {
        "interrupt-controller/arm-gic.h": (
            "#define GIC_SPI 0\n#define GIC_PPI 1\n"
            "#define GIC_CPU_MASK_SIMPLE(cpus) 0\n"
            "#define IRQ_TYPE_LEVEL_HIGH 4\n#define IRQ_TYPE_LEVEL_LOW 8\n"
        ),
        "gpio/gpio.h": "#define GPIO_ACTIVE_HIGH 0\n#define GPIO_ACTIVE_LOW 1\n",
        "input/input.h": (
            "#include <dt-bindings/input/linux-event-codes.h>\n"
            "#define MATRIX_KEY(row, col, key) (((row) << 24) | ((col) << 16) | (key))\n"
        ),
        "input/linux-event-codes.h": "".join(
            f"#define {name} {value}\n" for name, value in event_codes.items()
        ),
        "leds/common.h": '#define LED_FUNCTION_KBD_BACKLIGHT "kbd_backlight"\n',
    }
    for relative, contents in bindings.items():
        header = include / "dt-bindings" / relative
        header.parent.mkdir(parents=True, exist_ok=True)
        header.write_text(contents, encoding="ascii")


def _compile_target_dtb(tmp_path: Path, target: str, *, profile: str | None = None) -> Path:
    """Compile real board projections with syntax-only peripheral binding stubs."""
    config = targets.load_target(target, profile)
    platform = platforms.load_platform(config["platform"])
    source = tmp_path / "source"
    dts_directory = platform["linux"]["dts_directory"]
    projections = [
        (path, destination)
        for operation, _identity, destination, path in integration_inputs(target, config, platform)
        if operation.endswith("copy")
        and destination.startswith((f"{dts_directory}/", "include/dt-bindings/"))
    ]
    copy_steps(source, projections)
    for destination, contents in generated_linux_files(target, config, platform).items():
        if destination.startswith(f"{dts_directory}/"):
            (source / destination).write_bytes(contents)
    _write_peripheral_binding_stubs(source / "include")

    output = tmp_path / "output"
    write_profile_root(output, config)
    board = source / "arch/arm/boot/dts" / Path(config["linux"]["dtb"]).with_suffix(".dts")
    preprocessed = tmp_path / "board.dts"
    dtb = tmp_path / "board.dtb"
    run_process(
        [
            "cpp",
            "-nostdinc",
            "-undef",
            "-D__DTS__",
            "-x",
            "assembler-with-cpp",
            "-I",
            str(source / "include"),
            "-I",
            str(source / dts_directory),
            str(board),
            "-o",
            str(preprocessed),
        ],
        name=f"preprocess {target} {profile or 'default'} DT projections",
        timeout=30,
        check=True,
    )
    run_process(
        [
            "dtc",
            "-I",
            "dts",
            "-O",
            "dtb",
            "-i",
            str(output / "include/generated/fplinux"),
            "-o",
            str(dtb),
            str(preprocessed),
        ],
        name=f"compile {target} {profile or 'default'} DT projections",
        timeout=30,
        check=True,
    )
    return dtb


def test_compiled_board_includes_bluetooth_firmware_projection(tmp_path: Path) -> None:
    """The board DTS links its generated firmware names into the Bluetooth node."""
    dtb = _compile_target_dtb(tmp_path, "nokia-ta1618")
    path = "/soc/bluetooth@80000000"
    properties = exact_path_properties(dtb, path)[path]
    assert parse_nul_string_list(properties["firmware-name"], "firmware-name") == (
        "ums9117/ta1618-cm4.bin",
        "ums9117/ta1618-bt-config.bin",
        "ums9117/ta1618-bt-sprd.bin",
        "ums9117/ta1618-bt-rf-config.bin",
    )
    assert (
        parse_nul_string(properties["fplinux,fm-config-name"], "fplinux,fm-config-name")
        == "fplinux/ta1618-fm-config.bin"
    )


@pytest.mark.parametrize("profile", [None, "microsd-uboot"], ids=["ram", "card"])
@pytest.mark.parametrize(
    ("target", "expected"),
    [
        (
            "nokia-ta1618",
            {
                "fplinux,standby-wakeup-driver": b"ums9117-keypad\0",
                "fplinux,autosleep-power-source": b"sc2720-charger\0",
            },
        ),
        ("xiaomi-qin-1s-plus", {}),
    ],
)
def test_session_power_selectors_follow_platform_in_each_boot_tree(
    tmp_path: Path, target: str, profile: str | None, expected: dict[str, bytes]
) -> None:
    dtb = _compile_target_dtb(tmp_path, target, profile=profile)
    session = exact_path_properties(dtb, "/fplinux-session")["/fplinux-session"]
    selectors = ("fplinux,standby-wakeup-driver", "fplinux,autosleep-power-source")
    assert {name: session[name] for name in selectors if name in session} == expected
    assert "fplinux,autosleep-supply" not in session


@pytest.mark.parametrize(
    ("target", "radio"),
    [
        ("nokia-ta1618", "/soc/bluetooth@80000000"),
        ("inoi-244-modern-4g", "/soc/bluetooth@80000000"),
        ("bq-2830l-tank-connect-max", "/radio"),
        ("itel-neo-r60-plus", "/radio"),
        ("konrow-senior-280-plus", None),
    ],
)
def test_ums_ram_tree_marks_audio_and_radio_requirements(
    tmp_path: Path, target: str, radio: str | None
) -> None:
    """The gate leaves internal storage, USB and removable SD available."""
    dtb = _compile_target_dtb(tmp_path, target)
    gated = {"/soc/audio@40000000": ("fplinux,required-features", 1)}
    if radio:
        gated[radio] = (
            ("fplinux,required-any-feature", 14)
            if radio == "/radio"
            else ("fplinux,required-features", 2)
        )
    unaffected = ["/soc/nand-controller@21a00000", "/soc/mmc@20300000", "/soc/usb@20200000"]
    nodes = exact_path_properties(dtb, ("/chosen", "/fplinux-session", *gated, *unaffected))
    assert nodes["/fplinux-session"]["fplinux,features"] == bytes(4)
    assert nodes["/fplinux-session"]["fplinux,boot-purpose"] == bytes(4)
    for path, (name, mask) in gated.items():
        assert nodes[path][name] == mask.to_bytes(4, "big")
    for path in unaffected:
        assert "fplinux,required-features" not in nodes[path]
        assert "fplinux,required-any-feature" not in nodes[path]


def test_ums_ram_tree_preserves_separate_vibration_motor(tmp_path: Path) -> None:
    dtb = _compile_target_dtb(tmp_path, "nokia-ta1618")
    path = "/soc/spi@40600000/pmic@0/vibrator@e00"
    motor = exact_path_properties(dtb, path)[path]
    assert motor["status"] == b"okay\0"
    assert "fplinux,required-features" not in motor


def test_speaker_vibration_depends_on_gated_audio_device(tmp_path: Path) -> None:
    dtb = _compile_target_dtb(tmp_path, "inoi-244-modern-4g")
    path = "/soc/audio@40000000"
    audio = exact_path_properties(dtb, path)[path]
    assert audio["fplinux,speaker-vibration"] == b""
    assert audio["fplinux,required-features"] == b"\0\0\0\1"


def test_qin_compiled_display_retains_driver_and_firmware_identity(tmp_path: Path) -> None:
    dtb = _compile_target_dtb(tmp_path, "xiaomi-qin-1s-plus")
    path = "/spi@70b00000/display@0"
    timing_path = f"{path}/panel-timing"
    nodes = exact_path_properties(dtb, (path, timing_path))
    display = nodes[path]
    assert display["compatible"] == b"xiaomi,qin1splus-gc9307\0"
    assert display["format"] == b"r5g6b5\0"
    assert display["width-mm"] == display["height-mm"] == bytes(4)
    assert nodes[timing_path] == {
        "clock-frequency": (3625000).to_bytes(4, "big"),
        "hactive": (240).to_bytes(4, "big"),
        "hback-porch": bytes(4),
        "hfront-porch": bytes(4),
        "hsync-len": bytes(4),
        "vactive": (320).to_bytes(4, "big"),
        "vback-porch": bytes(4),
        "vfront-porch": bytes(4),
        "vsync-len": bytes(4),
    }
    target = targets.load_target("xiaomi-qin-1s-plus")
    generated = generated_linux_files(
        "xiaomi-qin-1s-plus", target, platforms.load_platform("sc9820e")
    )
    firmware = generated["firmware/xiaomi,qin1splus-gc9307.bin"]
    assert firmware == bytes.fromhex(
        "4d495049204442490000000000000001fe00ef003601983a01058501808601f8"
        "8701798901138b01808d01338e01ef8f0173e8021500ec03130288c30125c40116"
        "c9010aff016299013e9d014b98013e9c014bf006480e0a0a0636f206480e0a0a"
        "0636f106508faf3b3f7ff306508faf3b3f7f35010044020000110000017829002c00"
    )


def test_generic_gc9307_board_gets_complete_mode_from_component(tmp_path: Path) -> None:
    config = targets.load_target("xiaomi-qin-1s-plus")
    config["display"] = load_display(
        "peer",
        {
            "panel": "platforms/sc9820e/panels/gc9307-mipi-dbi-240x320.toml",
            "boot_font": "6x8",
        },
        platform="sc9820e",
    )
    generated = generated_linux_files("peer", config, platforms.load_platform("sc9820e"))
    directory = "arch/arm/boot/dts/unisoc"
    name = "fplinux-peer-panel.dtsi"
    (tmp_path / name).write_bytes(generated[f"{directory}/{name}"])
    source = tmp_path / "peer.dts"
    source.write_text(
        "/dts-v1/;\n"
        "/ {\n"
        "  gpio: gpio { gpio-controller; #gpio-cells = <2>; };\n"
        "  spi {\n"
        "    #address-cells = <1>; #size-cells = <0>;\n"
        "    display@0 {\n"
        "      reg = <0>; dc-gpios = <&gpio 1 0>; reset-gpios = <&gpio 2 1>;\n"
        "      spi-max-frequency = <12000000>; write-only;\n"
        '      /include/ "fplinux-peer-panel.dtsi"\n'
        "    };\n"
        "  };\n"
        "};\n",
        encoding="ascii",
    )
    dtb = tmp_path / "peer.dtb"
    run_process(
        ["dtc", "-I", "dts", "-O", "dtb", "-i", str(tmp_path), "-o", str(dtb), str(source)],
        name="compile generic GC9307 board",
        timeout=15,
        check=True,
    )
    path = "/spi/display@0"
    nodes = exact_path_properties(dtb, (path, f"{path}/panel-timing"))
    display = nodes[path]
    assert display["compatible"] == b"fplinux,gc9307-mipi-dbi-240x320\0panel-mipi-dbi-spi\0"
    assert display["format"] == b"r5g6b5\0"
    assert display["width-mm"] == display["height-mm"] == bytes(4)
    timing = nodes[f"{path}/panel-timing"]
    assert timing["clock-frequency"] == (3625000).to_bytes(4, "big")
    assert timing["hactive"] == (240).to_bytes(4, "big")
    assert timing["vactive"] == (320).to_bytes(4, "big")
    for name in (
        "hback-porch",
        "hfront-porch",
        "hsync-len",
        "vback-porch",
        "vfront-porch",
        "vsync-len",
    ):
        assert timing[name] == bytes(4)
    qin = targets.load_target("xiaomi-qin-1s-plus")
    qin_files = generated_linux_files(
        "xiaomi-qin-1s-plus", qin, platforms.load_platform("sc9820e")
    )
    assert (
        generated["firmware/fplinux,gc9307-mipi-dbi-240x320.bin"]
        == qin_files["firmware/xiaomi,qin1splus-gc9307.bin"]
    )


def test_qin_separate_vibration_motor_does_not_depend_on_audio(tmp_path: Path) -> None:
    dtb = _compile_target_dtb(tmp_path, "xiaomi-qin-1s-plus")
    path = "/spi@40380000/pmic@0/vibrator@eb4"
    motor = exact_path_properties(dtb, path)[path]
    assert motor["status"] == b"okay\0"
    assert "fplinux,required-features" not in motor
    assert "fplinux,required-any-feature" not in motor


def test_qin_ram_tree_marks_audio_and_radio_but_keeps_amp_reset_owner(
    tmp_path: Path,
) -> None:
    """Keep the PMIC, removable SD, USB and amplifier reset driver available."""
    dtb = _compile_target_dtb(tmp_path, "xiaomi-qin-1s-plus")
    gated = {
        "/spi@40380000/pmic@0/audio-capture@700": ("fplinux,required-features", 1),
        "/wcn-transport": ("fplinux,required-any-feature", 10),
        "/btwf": ("fplinux,required-any-feature", 10),
        "/bluetooth": ("fplinux,required-features", 2),
    }
    unaffected = (
        "/mmc@20600000",
        "/mmc@20300000",
        "/usb@20200000",
        "/spi@40380000/pmic@0",
        "/i2c@70700000",
        "/i2c@70700000/amplifier@59",
    )
    nodes = exact_path_properties(dtb, ("/chosen", "/fplinux-session", *gated, *unaffected))
    assert nodes["/fplinux-session"]["fplinux,features"] == bytes(4)
    assert nodes["/fplinux-session"]["fplinux,boot-purpose"] == bytes(4)
    for path, (name, mask) in gated.items():
        assert nodes[path][name] == mask.to_bytes(4, "big")
    for path in unaffected:
        assert "fplinux,required-features" not in nodes[path]
        assert "fplinux,required-any-feature" not in nodes[path]
    assert nodes["/i2c@70700000/amplifier@59"]["reset-gpios"]


@pytest.mark.parametrize(
    "target",
    ["nokia-ta1618", "xiaomi-qin-1s-plus", "bq-2830l-tank-connect-max", "inoi-244-modern-4g"],
)
def test_ram_session_binding_validates_features_and_power_selectors(
    tmp_path: Path, target: str
) -> None:
    """Validate projected bindings against compiled RAM trees and selector boundaries."""
    dtb = _compile_target_dtb(tmp_path, target)
    config = targets.load_target(target)
    platform = platforms.load_platform(config["platform"])
    destination = "Documentation/devicetree/bindings/firmware/fplinux,ram-session.yaml"
    projections = [
        (path, dest)
        for operation, _identity, dest, path in integration_inputs(target, config, platform)
        if operation.endswith("copy") and dest == destination
    ]
    source = tmp_path / "binding-source"
    copy_steps(source, projections)
    binding = source / destination
    schema = tmp_path / "ram-session-schema.json"
    for command in (
        ["dt-doc-validate", str(binding)],
        ["dt-mk-schema", "-j", "-o", str(schema), str(binding)],
    ):
        result = run_process(command, name="prepare RAM session binding", timeout=30, check=True)
        assert result.stdout + result.stderr == ""

    for value in (0, 15, 16):
        run_process(
            [
                "fdtput",
                "-t",
                "u",
                str(dtb),
                "/fplinux-session",
                "fplinux,features",
                str(value),
            ],
            name="set RAM session mode",
            timeout=15,
            check=True,
        )
        result = run_process(
            ["dt-validate", "-s", str(schema), "-l", "fplinux,ram-session", str(dtb)],
            name="validate RAM session mode",
            timeout=30,
            check=True,
        )
        diagnostics = result.stdout + result.stderr
        if value == 16:
            assert "fplinux,features" in diagnostics
        else:
            assert diagnostics == ""

    run_process(
        ["fdtput", "-t", "u", str(dtb), "/fplinux-session", "fplinux,features", "0"],
        name="restore valid RAM session mode",
        timeout=15,
        check=True,
    )
    for name in ("fplinux,standby-wakeup-driver", "fplinux,autosleep-power-source"):
        for selector, valid in (
            ("keypad-0", True),
            ("x" * 255, True),
            ("x" * 256, False),
            ("", False),
            ("bad/name", False),
            ("bad*", False),
        ):
            run_process(
                ["fdtput", "-t", "s", str(dtb), "/fplinux-session", name, selector],
                name="set RAM session selector",
                timeout=15,
                check=True,
            )
            result = run_process(
                ["dt-validate", "-s", str(schema), "-l", "fplinux,ram-session", str(dtb)],
                name="validate RAM session selector",
                timeout=30,
                check=True,
            )
            diagnostics = result.stdout + result.stderr
            if valid:
                assert diagnostics == ""
            else:
                assert name in diagnostics
        run_process(
            ["fdtput", "-t", "s", str(dtb), "/fplinux-session", name, "keypad-0"],
            name="restore valid RAM session selector",
            timeout=15,
            check=True,
        )


@pytest.mark.parametrize(
    ("target", "compatible", "control", "absent_control"),
    [
        ("nokia-110-4g", b"nokia,110-4g-bf30a2\0", "front-powerdown-gpios", "camera-core-supply"),
        ("inoi-244-modern-4g", b"byd,bf30a2\0", "camera-core-supply", "front-powerdown-gpios"),
    ],
)
def test_bf30a2_compiled_nodes_keep_power_controls_for_their_driver(
    tmp_path: Path, target: str, compatible: bytes, control: str, absent_control: str
) -> None:
    """The Nokia driver receives its extra GPIO and the ordinary sensor its core supply."""
    dtb = _compile_target_dtb(tmp_path, target)
    path = "/soc/i2c@70500000/camera@6e"
    sensor = exact_path_properties(dtb, (path,))[path]
    assert sensor["compatible"] == compatible
    assert control in sensor
    assert absent_control not in sensor
    assert {"avdd-supply", "iovdd-supply", "powerdown-gpios", "reset-gpios"} <= sensor.keys()


def test_bq_compiled_audio_supplies_external_speaker_waveform(tmp_path: Path) -> None:
    """The BQ audio node supplies its route and the exact active-high control delays."""
    dtb = _compile_target_dtb(tmp_path, "bq-2830l-tank-connect-max")
    path = "/soc/audio@40000000"
    audio = exact_path_properties(dtb, (path,))[path]
    assert audio["fplinux,headphone-fed-speaker"] == b""
    assert audio["fplinux,external-fm"] == b""
    assert audio["speaker-enable-gpios"][4:] == bytes.fromhex("00000072 00000000")
    assert audio["fplinux,speaker-enable-delays-us"] == b"\0\0\0\2" * 7
    assert audio["fplinux,speaker-off-delay-us"] == bytes.fromhex("000003e8")


@pytest.mark.parametrize(
    "target",
    [
        pytest.param("bq-2830l-tank-connect-max", id="bq"),
        pytest.param("itel-neo-r60-plus", id="itel"),
    ],
)
def test_compiled_external_fm_route_selects_iis1_pins(tmp_path: Path, target: str) -> None:
    """The external receiver route includes both IIS1 pin groups in the audio state."""
    dtb = _compile_target_dtb(tmp_path, target)
    audio_path = "/soc/audio@40000000"
    mux_path = "/soc/pinctrl@402a01b4/fm-pins"
    pad_path = "/soc/pinctrl@402a05b4/fm-pins"
    nodes = exact_path_properties(dtb, (audio_path, mux_path, pad_path))
    audio = nodes[audio_path]
    assert audio["fplinux,external-fm"] == b""
    state = {
        audio["pinctrl-0"][offset : offset + 4] for offset in range(0, len(audio["pinctrl-0"]), 4)
    }
    assert nodes[mux_path]["phandle"] in state
    assert nodes[pad_path]["phandle"] in state
    assert nodes[mux_path]["pinctrl-single,pins"] == b"".join(
        offset.to_bytes(4, "big") + value.to_bytes(4, "big")
        for offset, value in ((0, 0), (4, 0), (8, 0), (12, 0))
    )
    assert nodes[pad_path]["pinctrl-single,pins"] == b"".join(
        offset.to_bytes(4, "big") + value.to_bytes(4, "big")
        for offset, value in ((0, 0x2006), (4, 0x2001), (8, 0x2006), (12, 0x2006))
    )


@pytest.mark.parametrize(
    "target",
    [
        pytest.param("bq-2830l-tank-connect-max", id="bq"),
        pytest.param("itel-neo-r60-plus", id="itel"),
    ],
)
def test_compiled_marlin2_sdio_uses_four_bit_high_speed(tmp_path: Path, target: str) -> None:
    """Each board connects its four-bit SDIO host to the selected clock provider."""
    dtb = _compile_target_dtb(tmp_path, target)
    controller = "/radio/mmc@20400000"
    provider = "/clock-controller@21500074"
    nodes = exact_path_properties(dtb, (controller, provider))
    clock = nodes[provider]
    host = nodes[controller]
    assert host["clocks"][:4] == clock["phandle"]
    assert clock["clock-frequency"] == (192_000_000).to_bytes(4, "big")
    assert host["max-frequency"] == (48_000_000).to_bytes(4, "big")
    assert host["bus-width"] == b"\x00\x00\x00\x04"


@pytest.fixture(scope="module")
def display_bindings(tmp_path_factory: pytest.TempPathFactory) -> Path:
    """Process the shared display contract and both current and PWM bindings."""
    platform = ROOT / "platforms/ums9117/linux/overlay/Documentation/devicetree/bindings/display"
    konrow = (
        ROOT
        / "targets/konrow-senior-280-plus/linux/overlay/Documentation/devicetree/bindings/display"
    )
    work = tmp_path_factory.mktemp("display-bindings")
    display = work / "display"
    display.mkdir()
    bindings = (
        platform / "fplinux,ums9117-fb-common.yaml",
        platform / "fplinux,ums9117-fb.yaml",
        konrow / "fplinux,ums9117-konrow-senior-280-plus-lcm-fb.yaml",
    )
    schemas = [str(shutil.copy2(binding, display)) for binding in bindings]
    processed = work / "processed-schema.json"
    for command in (
        ["dt-doc-validate", *schemas],
        ["dt-mk-schema", "-j", "-o", str(processed), *schemas],
    ):
        result = run_process(command, name="process LCDC bindings", timeout=30, check=True)
        assert result.stdout + result.stderr == ""
    return processed


@pytest.mark.parametrize(
    ("target", "backlight", "levels"),
    [
        (
            "bq-2830l-tank-connect-max",
            "bq-2830l-backlight",
            [0, 5, 10, 15, 20, 25, 30, 35, 40, 45, 50],
        ),
        ("inoi-240-modern-4g", "inoi240-backlight", [0, 2, 5, 8, 10, 12, 15, 18, 20, 21, 24]),
        ("inoi-244-modern-4g", "inoi244-backlight", [0, 2, 5, 8, 10, 12, 15, 18, 20, 21, 24]),
        (
            "itel-neo-r60-plus",
            "itel-neo-r60-plus-backlight",
            [0, 5, 9, 14, 18, 23, 27, 32, 36, 41, 45],
        ),
        (
            "konrow-senior-280-plus",
            "konrow-senior-280-plus-backlight",
            [0, 25, 51, 76, 102, 127, 153, 178, 204, 229, 255],
        ),
        ("maxvi-k15n-4g", "maxvi-k15n-4g-backlight", [0, 3, 6, 9, 12, 16, 19, 22, 25, 28, 31]),
        ("nokia-110-4g", "nokia110-backlight", [0, 1, 3, 4, 6, 7, 8, 10, 11, 13, 14]),
        ("nokia-ta1618", "ta1618-backlight", [0, 4, 6, 7, 10, 12, 13, 15, 17, 18, 20]),
        ("uniwa-v1000-4g", "uniwa-v1000-backlight", [0, 3, 7, 10, 14, 17, 20, 24, 27, 31, 34]),
    ],
)
def test_compiled_board_display_supplies_brightness_configuration(
    tmp_path: Path, target: str, backlight: str, levels: list[int]
) -> None:
    from fplinux_cli.build.display import require_display_adapter  # noqa: PLC0415

    dtb = _compile_target_dtb(tmp_path, target)
    display = require_display_adapter("ums9117")
    assert display.display_brightness_from_dtb(dtb) == {"backlight": backlight, "levels": levels}


@pytest.mark.parametrize(
    ("target", "schema", "property_name", "invalid_values"),
    [
        (
            "konrow-senior-280-plus",
            "fplinux,ums9117-konrow-senior-280-plus-lcm-fb.yaml",
            "sprd,wled-current-levels",
            ["1", "0", "0", "34"],
        ),
        ("inoi-244-modern-4g", "fplinux,ums9117-fb.yaml", "sprd,wled-default-level", ["255"]),
        (
            "nokia-110-4g",
            "fplinux,ums9117-fb.yaml",
            "sprd,wled-default-level",
            ["255"],
        ),
        (
            "uniwa-v1000-4g",
            "fplinux,ums9117-fb.yaml",
            "sprd,wled-default-level",
            ["255"],
        ),
    ],
)
def test_compiled_display_applies_the_board_brightness_policy(  # noqa: PLR0913 -- fixtures and independent board inputs.
    tmp_path: Path,
    display_bindings: Path,
    *,
    target: str,
    schema: str,
    property_name: str,
    invalid_values: list[str],
) -> None:
    """Validate real DBI and SPI trees and reject a setting in the wrong backlight mode."""
    dtb = _compile_target_dtb(tmp_path, target)
    command = [
        "dt-validate",
        "-s",
        str(display_bindings),
        "-l",
        schema,
        str(dtb),
    ]
    valid = run_process(command, name=f"validate {target} display", timeout=30, check=True)
    assert valid.stdout + valid.stderr == ""

    run_process(
        ["fdtput", "-t", "u", str(dtb), "/soc/display@20800000", property_name, *invalid_values],
        name=f"replace {target} brightness property",
        timeout=15,
        check=True,
    )
    invalid = run_process(command, name=f"reject invalid {target} display", timeout=30, check=True)
    diagnostics = invalid.stdout + invalid.stderr
    assert schema in diagnostics
    assert property_name in diagnostics


@pytest.mark.parametrize(
    ("target", "schema"),
    [
        ("nokia-110-4g", "fplinux,ums9117-fb.yaml"),
        ("uniwa-v1000-4g", "fplinux,ums9117-fb.yaml"),
    ],
)
def test_compiled_spi_display_rejects_dbi_resources(
    tmp_path: Path, display_bindings: Path, target: str, schema: str
) -> None:
    dtb = _compile_target_dtb(tmp_path, target)
    run_process(
        [
            "fdtput",
            "-t",
            "s",
            str(dtb),
            "/soc/display@20800000",
            "reg-names",
            "lcdc",
            "lcm",
            "lcm-command",
            "lcm-data",
            "ap-ahb-gate-set",
            "ap-ahb-reset-set",
            "ap-ahb-reset-clear",
            "pinmux",
            "pinconf",
            "pinmux-data",
            "pinconf-data",
        ],
        name=f"replace {target} SPI resources",
        timeout=15,
        check=True,
    )
    result = run_process(
        ["dt-validate", "-s", str(display_bindings), "-l", schema, str(dtb)],
        name=f"reject {target} DBI resources",
        timeout=30,
        check=True,
    )
    diagnostics = result.stdout + result.stderr
    assert schema in diagnostics
    assert "reg-names" in diagnostics


@pytest.mark.parametrize(
    "target",
    [
        "bq-2830l-tank-connect-max",
        "inoi-240-modern-4g",
        "inoi-244-modern-4g",
        "itel-neo-r60-plus",
        "maxvi-k15n-4g",
        "nokia-110-4g",
        "nokia-ta1618",
        "uniwa-v1000-4g",
    ],
)
def test_compiled_spi_nand_leaves_chip_identification_to_reader(
    tmp_path: Path, target: str
) -> None:
    """SPI board wiring does not restrict the chip ID or fix its geometry."""
    dtb = _compile_target_dtb(tmp_path, target)
    path = "/soc/nand-controller@21a00000"
    properties = exact_path_properties(dtb, (path,))[path]
    assert properties["compatible"] == b"fplinux,ums9117-nandc-ro\0"
    assert "fplinux,nand-id" not in properties
    assert properties["sprd,pinconf-values"] == bytes.fromhex("00300000" * 14 + "0030008000301000")
    declaration = targets.load_target(target)["nand"]
    assert "id" not in declaration
    assert "raw_page_bytes" not in declaration


def test_compiled_peer_nand_uses_captured_interface_not_new_checkout(tmp_path: Path) -> None:
    linux_inputs.platform(tmp_path, "ums9117", source_lock="base", arch="arm")
    linux_inputs.write(
        tmp_path,
        "platforms/ums9117/build/linux.py",
        (ROOT / "platforms/ums9117/build/linux.py").read_text(encoding="utf-8"),
    )
    manifest = linux_inputs.target(tmp_path, "phone", platform_name="ums9117")
    declaration = manifest.read_text(encoding="utf-8") + '\n[nand]\ninterface = "spi"\n'
    manifest.write_text(declaration, encoding="utf-8")
    captured = {
        path.relative_to(tmp_path).as_posix(): path.read_bytes()
        for path in tmp_path.rglob("*")
        if path.is_file()
    }
    parallel = (
        '[nand]\ninterface = "parallel"\nid = 0xba98\nraw_page_bytes = 1088\n'
        "page_main_bytes = 1024\noob_bytes = 64\npages_per_block = 64\n"
        'block_count = 2048\necc_format = "ums9117-bch12"\n'
    )
    manifest.write_text(declaration.replace('[nand]\ninterface = "spi"\n', parallel))
    sources = {
        "base": {
            "version": "test",
            "name": "linux-test.tar.xz",
            "url": "https://example.invalid/linux-test.tar.xz",
            "algorithm": "sha256",
            "checksum": "1" * 64,
        }
    }
    work = tmp_path / "compile"
    work.mkdir()
    (work / "ums9117-nand-readonly.dtsi").write_text("/ { nandc: nand {}; };\n")
    (work / "ums9117-nand-spi-pinconf.dtsi").write_text("")
    source = work / "board.dts"
    source.write_text('/dts-v1/;\n#include "nand.dtsi"\n')
    for label, snapshot, expected in (
        ("captured", captured, b"fplinux,ums9117-nandc-ro\0"),
        ("live", None, b"fplinux,ums9117-nandc-parallel-ro\0"),
    ):
        (peer,) = discover_linux_targets(
            tmp_path, sources, "1" * 64, platform="ums9117", captured=snapshot
        )
        generated = generated_linux_files(peer.name, peer.config, peer.platform)
        (work / "nand.dtsi").write_bytes(generated["arch/arm/boot/dts/fplinux-phone-nand.dtsi"])
        preprocessed = work / f"{label}.dts"
        dtb = work / f"{label}.dtb"
        run_process(
            [
                "cpp",
                "-nostdinc",
                "-undef",
                "-x",
                "assembler-with-cpp",
                "-I",
                str(work),
                str(source),
                "-o",
                str(preprocessed),
            ],
            name=f"preprocess {label} NAND projection",
            timeout=15,
            check=True,
        )
        run_process(
            ["dtc", "-I", "dts", "-O", "dtb", "-o", str(dtb), str(preprocessed)],
            name=f"compile {label} NAND projection",
            timeout=15,
            check=True,
        )
        properties = exact_path_properties(dtb, "/nand")["/nand"]
        assert properties["compatible"] == expected


def test_konrow_compiled_nand_uses_parallel_reader(tmp_path: Path) -> None:
    """The parallel reader owns the fixed ID and needs the full parallel pin range."""
    dtb = _compile_target_dtb(tmp_path, "konrow-senior-280-plus")
    path = "/soc/nand-controller@21a00000"
    properties = exact_path_properties(dtb, (path,))[path]

    assert properties["compatible"] == b"fplinux,ums9117-nandc-parallel-ro\0"
    assert "fplinux,nand-id" not in properties
    assert len(properties["sprd,pinconf-values"]) == 17 * 4
    nand = targets.load_target("konrow-senior-280-plus")["nand"]
    assert nand["interface"] == "parallel"
    assert nand["id"] == 0xBA98
    assert nand["raw_page_bytes"] == 1088


@pytest.fixture
def nokia110_microsd_dtb(tmp_path: Path) -> Path:
    """Compile the board's DT projections; binding stubs do not validate peripherals."""
    return _compile_target_dtb(tmp_path, "nokia-110-4g", profile="microsd-uboot")


def test_qin_compiled_ram_tree_has_canonical_initrd_markers_and_ram_bootargs(
    tmp_path: Path,
) -> None:
    """The real projection compiles with one root include owning both initrd cells."""
    dtb = _compile_target_dtb(tmp_path, "xiaomi-qin-1s-plus")
    nodes = exact_path_properties(dtb, ("/chosen", "/memory@80000000"))
    chosen = nodes["/chosen"]
    assert chosen["linux,initrd-start"] == bytes.fromhex("e5e5e5e5")
    assert chosen["linux,initrd-end"] == bytes.fromhex("f6f6f6f6")
    assert chosen["rng-seed"] == bytes([0xA1]) * 64
    bootargs = parse_nul_string(chosen["bootargs"], "bootargs").split()
    assert "init=/init" in bootargs
    assert "rdinit=/init" in bootargs
    assert not any(argument.startswith("root=") for argument in bootargs)
    memory = nodes["/memory@80000000"]
    assert memory["device_type"] == b"memory\0"
    assert memory["reg"] == bytes.fromhex("8000000020000000")


def test_qin_compiled_keymaps_publish_phone_role_codes(tmp_path: Path) -> None:
    """The board's matrix and GPIO keys deliver the phone application's Linux key ABI."""
    dtb = _compile_target_dtb(tmp_path, "xiaomi-qin-1s-plus")
    gpio_codes = {
        "key-0": "00000200",
        "key-1": "00000201",
        "key-2": "00000202",
        "key-3": "00000203",
        "key-5": "00000205",
        "key-7": "00000207",
        "key-8": "00000208",
        "key-9": "00000209",
        "key-hash": "0000020b",
        "key-star": "0000020a",
        "key-back": "000000b8",
        "key-power": "00000074",
    }
    paths = ("/keypad@40250000", "/gpio-keys", *(f"/gpio-keys/{key}" for key in gpio_codes))
    nodes = exact_path_properties(dtb, paths)
    assert nodes["/keypad@40250000"]["linux,keymap"] == bytes.fromhex(
        "000001bd 0001006a 00020069 01000067 01010160 0102006c 020000b7 02010204 02020206"
    )
    assert nodes["/gpio-keys"]["compatible"] == b"xiaomi,qin1s-plus-gpio-keys\0"
    for key, expected_code in gpio_codes.items():
        assert nodes[f"/gpio-keys/{key}"]["linux,code"] == bytes.fromhex(expected_code)


def test_konrow_compiled_keymap_uses_measured_keys_for_navigation(tmp_path: Path) -> None:
    """The physical green and side keys provide OK and arrows without phantom roles."""
    dtb = _compile_target_dtb(tmp_path, "konrow-senior-280-plus")
    path = "/soc/keypad@40250000"
    keymap = exact_path_properties(dtb, (path,))[path]["linux,keymap"]
    roles = {}
    for offset in range(0, len(keymap), 4):
        entry = int.from_bytes(keymap[offset : offset + 4], "big")
        code = entry & 0xFFFF
        if code in (0x0069, 0x006A, 0x0160, 0x01BD):
            roles[entry >> 16] = code
    assert roles == {0x0004: 0x006A, 0x0104: 0x0069, 0x0400: 0x0160}


@pytest.mark.parametrize(
    ("target_name", "card_path"),
    [
        ("nokia-ta1618", "/soc/mmc@20300000"),
        ("xiaomi-qin-1s-plus", "/mmc@20300000"),
    ],
)
def test_compiled_micro_sd_slot_uses_fixed_session_properties(
    tmp_path: Path, target_name: str, card_path: str
) -> None:
    """Both slot trees describe SD cards without powered card replacement."""
    dtb = _compile_target_dtb(tmp_path, target_name)
    card = exact_path_properties(dtb, (card_path,))[card_path]
    assert card["status"] == b"okay\0"
    assert card["non-removable"] == b""
    assert card["no-mmc"] == b""
    assert "cd-gpios" not in card


def test_konrow_compiled_peripherals_enable_card_headphones_and_battery(tmp_path: Path) -> None:
    """The DT exposes a fixed-session card, headphone-only audio and calibrated FGU."""
    dtb = _compile_target_dtb(tmp_path, "konrow-senior-280-plus")
    nodes = exact_path_properties(
        dtb,
        (
            "/soc/mmc@20300000",
            "/soc/audio@40000000",
            "/soc/spi@40600000/pmic@0/fuel-gauge",
            "/soc/spi@40600000/pmic@0/keypad-backlight@df8",
        ),
    )
    card = nodes["/soc/mmc@20300000"]
    assert card["status"] == b"okay\0"
    assert card["non-removable"] == b""
    audio = nodes["/soc/audio@40000000"]
    assert audio["status"] == b"okay\0"
    assert audio["pinctrl-names"] == b"audio\0"
    assert audio["firmware-name"] == b"fplinux/konrow280plus-audio-profile.bin\0"
    assert audio["fplinux,audio-outputs"] == bytes.fromhex("00000001")
    assert "fplinux,microphone-capture" not in audio
    assert "speaker-enable-gpios" not in audio
    gauge = nodes["/soc/spi@40600000/pmic@0/fuel-gauge"]
    assert gauge["status"] == b"okay\0"
    assert gauge["fplinux,current-calibration"] == bytes.fromhex("0000000a 00000014")
    light = nodes["/soc/spi@40600000/pmic@0/keypad-backlight@df8"]
    assert light["status"] == b"okay\0"
    assert light["fplinux,current-code"] == bytes.fromhex("0000000d")


def test_uniwa_compiled_keymap_exposes_the_additional_volume_column(tmp_path: Path) -> None:
    """The compiled map assigns volume roles and preserves an unnamed key."""
    dtb = _compile_target_dtb(tmp_path, "uniwa-v1000-4g")
    path = "/soc/keypad@40250000"
    keymap = exact_path_properties(dtb, (path,))[path]["linux,keymap"]
    column = {}
    for offset in range(0, len(keymap), 4):
        entry = int.from_bytes(keymap[offset : offset + 4], "big")
        position = entry >> 16
        if position & 0xFF == 4:
            column[position] = entry & 0xFFFF
    assert column == {0x0004: 114, 0x0104: 240, 0x0204: 115, 0x0304: 115, 0x0404: 114}


def test_nokia110_compiled_microsd_tree_preserves_the_boot_display_reservation(
    nokia110_microsd_dtb: Path,
) -> None:
    """The board DTB keeps Linux RAM and scanout memory compatible with the SD handoff."""
    layout = {
        "ram_base": 0x80000000,
        "ram_size": 0x04000000,
        "fdt_load": 0x83E00000,
        "fdt_size": 0x00010000,
        "fdt_pad": 0x00003000,
        "framebuffer": 0x83F00000,
        "framebuffer_size": 0x00100000,
    }
    verify_profile_dtb_layout(
        nokia110_microsd_dtb, layout, {"base": 0x80200000, "size": 0x03C00000}
    )
    nodes = exact_path_properties(
        nokia110_microsd_dtb, ("/memory@80200000", "/reserved-memory/framebuffer@83f00000")
    )
    assert nodes["/memory@80200000"]["reg"] == b"\x80\x20\x00\x00\x03\xc0\x00\x00"
    reservation = nodes["/reserved-memory/framebuffer@83f00000"]
    assert reservation["reg"] == b"\x83\xf0\x00\x00\x00\x10\x00\x00"
    assert reservation["no-map"] == b""


def test_konrow_compiled_microsd_tree_preserves_the_boot_display_reservation(
    tmp_path: Path,
) -> None:
    """The compact board layout keeps Linux RAM and scanout memory separate."""
    dtb = _compile_target_dtb(tmp_path, "konrow-senior-280-plus", profile="microsd-uboot")
    layout = {
        "ram_base": 0x80000000,
        "ram_size": 0x03000000,
        "fdt_load": 0x82E00000,
        "fdt_size": 0x00010000,
        "fdt_pad": 0x00003000,
        "framebuffer": 0x82F00000,
        "framebuffer_size": 0x00100000,
    }
    verify_profile_dtb_layout(dtb, layout, {"base": 0x80200000, "size": 0x02C00000})
    nodes = exact_path_properties(
        dtb, ("/memory@80200000", "/reserved-memory/framebuffer@82f00000")
    )
    assert nodes["/memory@80200000"]["reg"] == bytes.fromhex("80200000 02c00000")
    reservation = nodes["/reserved-memory/framebuffer@82f00000"]
    assert reservation["reg"] == bytes.fromhex("82f00000 00100000")
    assert reservation["no-map"] == b""


class NewTargetDeviceTreeTests:
    """Compile a generated board with its declared platform and target overlays."""

    def test_new_target_compiles_with_its_own_board_identity(
        self, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """The projected DTB carries the requested identity and required boot nodes."""
        root = tmp_path / "checkout"
        for relative in ("platforms/ums9117", "platforms/shared/linux", "include", "profiles"):
            shutil.copytree(ROOT / relative, root / relative)
        shutil.copy2(ROOT / "sources.lock.toml", root)
        (root / "targets").mkdir()
        monkeypatch.setattr(common, "ROOT", root)

        target = "hammer-horizon-lte"
        target_new.create_target(
            target,
            platform=None,
            brand="HAMMER",
            product="Horizon LTE",
            compatible=None,
        )
        dtb = _compile_target_dtb(tmp_path, target)

        usb_path = "/soc/usb@20200000"
        supply_path = "/soc/spi@40600000/pmic@0/regulators/LDO_USB33"
        nodes = exact_path_properties(dtb, ("/", usb_path, supply_path, "/fplinux-session"))
        usb = nodes[usb_path]
        assert parse_nul_string(usb["compatible"], "compatible") == "sprd,ums9117-musb"
        assert usb["vddusb-supply"] == nodes[supply_path]["phandle"]
        assert nodes["/fplinux-session"]["compatible"] == b"fplinux,ram-session\0"
        properties = nodes["/"]
        assert parse_nul_string(properties["model"], "model") == "HAMMER Horizon LTE"
        assert parse_nul_string_list(properties["compatible"], "compatible") == (
            "hammer,horizon-lte",
            "sprd,ums9117",
        )


class LinuxMachineBindingTests:
    """Validate generated board schemas together through real dtschema tools."""

    @pytest.fixture(scope="class")
    @classmethod
    def processed_schema(cls) -> Iterator[Path]:
        """Process both board bindings once for the class's identity cases."""
        identities = (
            {"display_name": "First phone", "compatible": "test,first"},
            {"display_name": "Second phone", "compatible": "test,second"},
        )
        platform = {"display_name": "Test SoC", "compatible": "test,soc"}
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            bindings = []
            for identity in identities:
                path = work / linux_machine_binding_path(identity, arch="arm")
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(linux_machine_binding(identity, platform, arch="arm"))
                bindings.append(str(path))
            processed = work / "processed-schema.json"
            for command in (
                ["dt-doc-validate", *bindings],
                ["dt-mk-schema", "-j", "-o", str(processed), *bindings],
            ):
                result = run_process(
                    command,
                    name="validate generated board schemas",
                    timeout=30,
                    check=True,
                )
                assert result.stdout + result.stderr == ""
            yield processed

    @pytest.mark.parametrize(
        ("compatible", "model", "expected_model"),
        [
            pytest.param("test,first", "First phone", None, id="first-board"),
            pytest.param("test,second", "Second phone", None, id="second-board"),
            pytest.param("test,first", "Wrong model", "First phone", id="first-wrong-model"),
            pytest.param("test,second", "Wrong model", "Second phone", id="second-wrong-model"),
        ],
    )
    def test_boards_sharing_a_soc_validate_only_their_own_identity(
        self,
        processed_schema: Path,
        tmp_path: Path,
        compatible: str,
        model: str,
        expected_model: str | None,
    ) -> None:
        """A shared fallback produces no duplicate schema or wrong-board validation."""
        dtb = tmp_path / "board.dtb"
        dtb.write_bytes(
            binary_tree(
                [
                    ("compatible", f"{compatible}\0test,soc\0".encode()),
                    ("model", f"{model}\0".encode()),
                    ("#address-cells", b"\0\0\0\1"),
                    ("#size-cells", b"\0\0\0\1"),
                ],
                [],
            )
        )
        result = run_process(
            ["dt-validate", "-s", str(processed_schema), str(dtb)],
            name="validate binary board identity",
            timeout=30,
            check=True,
        )
        diagnostics = result.stdout + result.stderr
        if expected_model is None:
            assert diagnostics == ""
        else:
            assert "model" in diagnostics
            assert expected_model in diagnostics


class LinuxDeviceTreeProfileTests:
    """Keep multiple DT identities and root profiles separate in compiled output."""

    def test_boards_and_profiles_compile_from_unchanged_shared_sources(self) -> None:
        """A shared source directory supports RAM, microSD and another board's DTB."""
        identities = {
            "first": {"display_name": "First phone", "compatible": "test,first"},
            "second": {"display_name": "Second phone", "compatible": "test,second"},
        }
        platform = {"display_name": "Test SoC", "compatible": "test,soc"}
        ram: dict[str, Any] = {"linux": {"root": {"kind": "initramfs"}}}
        microsd: dict[str, Any] = {
            "linux": {
                "root": {
                    "kind": "external",
                    "partuuid": "46504c58-02",
                    "filesystem": "ext4",
                    "wait_seconds": 10,
                }
            }
        }
        with tempfile.TemporaryDirectory() as name:
            work = Path(name)
            source = work / "source"
            source.mkdir()
            for target, identity in identities.items():
                (source / linux_identity_dtsi_name(target)).write_bytes(
                    linux_identity_dtsi(identity, platform)
                )
            identity_tree = (TREE_FIXTURES / "identity.dts.fixture").read_text(encoding="ascii")
            for target in ("first", "second"):
                (source / f"{target}.dts").write_text(
                    identity_tree.format(target=target), encoding="ascii"
                )
            (source / "common.dtsi").write_text(
                '/ { chosen { /include/ "fplinux-root.dtsi" }; };\n'
            )
            makefile = work / "Makefile"
            makefile.write_text(
                (TREE_FIXTURES / "consumer.make.fixture")
                .read_text(encoding="ascii")
                .format(include=ROOT / "platforms/ums9117/linux/fragments/dts/unisoc.Makefile"),
                encoding="ascii",
            )
            before = {path.name: path.read_bytes() for path in source.iterdir()}
            for path in source.iterdir():
                path.chmod(0o444)
            source.chmod(0o555)
            outputs: dict[tuple[str, str], bytes] = {}
            try:
                for target, profile, config in (
                    ("first", "default", ram),
                    ("first", "microsd-uboot", microsd),
                    ("second", "default", ram),
                    ("first", "default", ram),
                ):
                    output = work / "outputs" / target / profile
                    write_profile_root(output, config)
                    run_process(
                        [
                            "make",
                            "--no-print-directory",
                            "-f",
                            str(makefile),
                            f"src={source}",
                            f"objtree={output}",
                            f"board={target}",
                        ],
                        name="compile profile DTB with host dtc",
                        timeout=30,
                        check=True,
                    )
                    dtb = (output / "board.dtb").read_bytes()
                    key = (target, profile)
                    if key in outputs:
                        assert (dtb) == (outputs[key])
                    outputs[key] = dtb
                assert ({path.name: path.read_bytes() for path in source.iterdir()}) == (before)
            finally:
                source.chmod(0o755)
                for path in source.iterdir():
                    path.chmod(0o644)

            for (target, profile), dtb in outputs.items():
                nodes = exact_path_properties(dtb, ("/", "/chosen"))
                assert (parse_nul_string(nodes["/"]["model"], "model")) == (
                    "First phone" if target == "first" else "Second phone"
                )
                assert (parse_nul_string_list(nodes["/"]["compatible"], "compatible")) == (
                    ("test,first", "test,soc")
                    if target == "first"
                    else ("test,second", "test,soc")
                )
                bootargs = parse_nul_string(nodes["/chosen"]["bootargs"], "bootargs").split()
                if profile == "default":
                    assert ("rdinit=/init") in (bootargs)
                    assert ("init=/init") in (bootargs)
                    assert not (any(arg.startswith("root=") for arg in bootargs))
                else:
                    for argument in (
                        "root=PARTUUID=46504c58-02",
                        "rootfstype=ext4",
                        "rootwait=10",
                        "rw",
                        "init=/sbin/init",
                    ):
                        assert (argument) in (bootargs)
                    assert not (any(arg.startswith("rdinit=") for arg in bootargs))
