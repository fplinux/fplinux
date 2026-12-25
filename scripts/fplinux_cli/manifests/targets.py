# SPDX-License-Identifier: GPL-2.0-only
"""Combine one board with its platform and boot profile."""

from __future__ import annotations

from itertools import pairwise
from pathlib import PurePosixPath
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.common import fail, load_toml
from fplinux_cli.device_data.nand_geometry import validate_nand_declaration
from fplinux_cli.manifests.audio import (
    AUDIO_POLICY_FIELDS,
    AudioPolicyError,
    audio_policy_from_profile,
)
from fplinux_cli.manifests.display import display_backlight_name, load_display
from fplinux_cli.manifests.identity import (
    IdentityError,
    validate_build_type,
    validate_record_prefix,
    validate_target_identity,
)
from fplinux_cli.manifests.linux import (
    linux_adapter_audio_policy,
    linux_adapter_nand_policy,
    linux_storage_policy,
    load_linux_adapter,
    normalize_linux_integration,
    wcn_firmware_declaration,
)
from fplinux_cli.manifests.paths import (
    declared_boot_profiles,
    normalize_profile,
    target_directory,
)
from fplinux_cli.manifests.platform_code import load_platform_module
from fplinux_cli.manifests.platforms import load_platform_definition
from fplinux_cli.manifests.profiles import load_profile
from fplinux_cli.manifests.values import (
    VALUE_NAME,
    basename_value,
    exact_table,
    firmware_array,
    integer_value,
    nonempty_string,
    package_array,
    relative_value,
)

if TYPE_CHECKING:
    from pathlib import Path


def load_target(
    target: str,
    profile: str | None = None,
    *,
    build_type: str = "release",
    root: Path | None = None,
) -> dict[str, Any]:
    """Combine shared boot policy with one board and platform configuration."""
    profile = normalize_profile(profile)
    try:
        build_type = validate_build_type(build_type)
    except IdentityError as error:
        fail(str(error))
    source_root = common.ROOT if root is None else root
    path = target_directory(target, root=source_root) / "target.toml"
    if path.is_symlink() or not path.is_file():
        fail(f"unknown target: {target}")
    raw = load_toml(path)
    config = exact_table(
        raw,
        {
            "identity",
            *({"microsd"} if "microsd" in raw else set()),
            *({"device_data"} if "device_data" in raw else set()),
            *({"bluetooth"} if "bluetooth" in raw else set()),
            *({"audio_profile"} if "audio_profile" in raw else set()),
            *({"fm_radio"} if "fm_radio" in raw else set()),
            *({"lte_calibration"} if "lte_calibration" in raw else set()),
            *({"modem_dsp"} if "modem_dsp" in raw else set()),
            *({"mocord"} if "mocord" in raw else set()),
            *({"wcn_firmware"} if "wcn_firmware" in raw else set()),
            *({"loader"} if "loader" in raw else set()),
            *({"nand"} if "nand" in raw else set()),
            *({"emmc"} if "emmc" in raw else set()),
            *({"display_brightness"} if "display_brightness" in raw else set()),
            *({"display"} if "display" in raw else set()),
            "platform",
            "rootfs",
            *({"bundle"} if "bundle" in raw else set()),
            "linux",
            "bootstrap",
            "adapter",
        },
        f"target {target}",
    )
    try:
        identity = validate_target_identity(config.get("identity"), f"target {target} identity")
    except IdentityError as error:
        fail(str(error))
    config["identity"] = identity
    platform_name = nonempty_string(config.get("platform"), f"target {target} platform")
    if VALUE_NAME.fullmatch(platform_name) is None:
        fail(f"target {target} has invalid platform: {path}")
    config["display"] = load_display(
        target, config.get("display"), platform=platform_name, root=source_root
    )
    if "display_brightness" in config:
        display_brightness = config["display_brightness"]
        display_backlight_name(display_brightness)
        levels = display_brightness["levels"]
        if not isinstance(levels, list) or len(levels) != 11:
            fail("target display_brightness levels must contain exactly 11 raw values")
        for index, value in enumerate(levels):
            integer_value(value, f"target display_brightness levels[{index}]", bounds=(0, 65535))
        if levels[0] != 0 or any(a >= b for a, b in pairwise(levels)):
            fail("target display_brightness levels must start at 0 and strictly ascend")
    platform, manifest = load_platform_definition(platform_name, root=source_root)
    nand = config.get("nand")
    if "nand" in config:
        if not isinstance(nand, dict):
            fail("target nand must be a table")
        if "raw_device" in nand:
            fail("target nand raw_device is owned by the platform")
        raw_device = platform["linux"].get("nand_raw_device")
        if raw_device is None:
            fail("target nand requires a platform NAND reader")
        nand = {"raw_device": raw_device, **nand}
        try:
            validate_nand_declaration(nand, name="target nand")
            if "ecc_format" in nand:
                adapter = load_platform_module(
                    source_root / "platforms" / platform_name / "host/adapter.py"
                )
                validate_ecc = getattr(adapter, "validate_nand_ecc", None)
                if not callable(validate_ecc):
                    fail("target nand ECC is not supported by the selected platform")
                validate_ecc(nand, name="target nand")
        except ValueError as error:
            fail(str(error))
        config["nand"] = nand
    raw_bundle = config.get("bundle", {})
    bundle = exact_table(
        raw_bundle,
        {"packages"} if isinstance(raw_bundle, dict) and "packages" in raw_bundle else set(),
        "target bundle",
    )
    bundle["packages"] = package_array(bundle.get("packages", []), "target bundle packages")
    config["bundle"] = bundle
    rootfs = exact_table(config.get("rootfs"), {"packages"}, "target rootfs")
    target_rootfs_packages = package_array(rootfs.get("packages"), "target rootfs packages")

    raw_linux = config.get("linux")
    linux = exact_table(
        raw_linux,
        {
            "dtb",
            *manifest.TARGET_LINUX_FIELDS,
            "memory",
            "debug_dtb",
            *({"patches"} if isinstance(raw_linux, dict) and "patches" in raw_linux else set()),
            "overlay",
            *({"copies"} if isinstance(raw_linux, dict) and "copies" in raw_linux else set()),
            "appends",
            *(
                {"additional_forbidden_config"}
                if isinstance(raw_linux, dict) and "additional_forbidden_config" in raw_linux
                else set()
            ),
            *(
                {"additional_forbidden_dtb_markers"}
                if isinstance(raw_linux, dict) and "additional_forbidden_dtb_markers" in raw_linux
                else set()
            ),
            *(
                {"dt_config_checks"}
                if isinstance(raw_linux, dict) and "dt_config_checks" in raw_linux
                else set()
            ),
        },
        "target linux",
    )
    linux_adapter = load_linux_adapter(path.parents[2], platform_name)
    linux["nand"] = linux_adapter_nand_policy(linux_adapter, nand, linux)
    memory = exact_table(linux.get("memory"), {"base", "size"}, "target linux memory")
    for key in ("base", "size"):
        integer_value(
            memory[key], f"target linux memory {key}", bounds=(0, 0xFFFFFFFF), alignment=0x1000
        )
    if not memory["size"] or memory["base"] + memory["size"] > 0x100000000:
        fail("target linux memory range is invalid")
    relative_value(linux.get("dtb"), "target linux dtb")
    relative_value(linux.get("debug_dtb"), "target linux debug_dtb")
    linux.update(
        normalize_linux_integration(
            linux,
            "target linux",
            root=path.parents[2],
            source_base=PurePosixPath("targets") / target,
        )
    )
    linux.update(
        linux_storage_policy(
            linux.pop("additional_forbidden_config", []),
            linux.pop("additional_forbidden_dtb_markers", []),
            emmc_read_only="emmc" in config,
        )
    )

    manifest.normalize_target(config, platform, path.parent)
    bootstrap = config["bootstrap"]
    for key in ("image", "map"):
        relative_value(bootstrap[key], f"target bootstrap {key}")
    try:
        bootstrap["record_prefix"] = validate_record_prefix(bootstrap["record_prefix"])
    except IdentityError as error:
        fail(str(error))
    for key in ("session_name", "boot_instructions"):
        nonempty_string(config["adapter"][key], f"target adapter {key}")

    if (profile or "default") not in declared_boot_profiles(config):
        fail(f"target {target} does not support profile {profile}")
    selected_profile = load_profile(
        profile or "default", platform, config, manifest=manifest, source_root=source_root
    )
    if identity["compatible"] == platform["identity"]["compatible"]:
        fail("target and platform compatibles must be distinct")
    config["linux"] = {
        **linux,
        "dt_config_checks": [*platform["linux"]["dt_config_checks"], *linux["dt_config_checks"]],
        "root": selected_profile["linux"]["root"],
    }
    device_data_groups: dict[str, list[dict[str, Any]]] = {}
    audio_fields = AUDIO_POLICY_FIELDS | {"outputs"}
    config["audio_policy"] = audio_policy_from_profile(None)
    if "bluetooth" in config:
        bluetooth = exact_table(config.pop("bluetooth"), {"firmware"}, "target bluetooth")
        device_data_groups["bluetooth"] = firmware_array(
            bluetooth["firmware"],
            "target bluetooth firmware",
            size_required=False,
        )
    if "audio_profile" in config:
        raw_audio_profile = config.pop("audio_profile")
        declared_audio_fields = (
            set(raw_audio_profile) if isinstance(raw_audio_profile, dict) else set()
        )
        audio_profile = exact_table(
            raw_audio_profile,
            {"firmware", *(audio_fields & declared_audio_fields)},
            "target audio-profile",
        )
        try:
            config["audio_policy"] = linux_adapter_audio_policy(linux_adapter, audio_profile)
        except AudioPolicyError as error:
            fail(str(error))
        device_data_groups["audio-profile"] = firmware_array(
            audio_profile["firmware"],
            "target audio-profile firmware",
        )
    if "fm_radio" in config:
        fm_radio = exact_table(config.pop("fm_radio"), {"firmware"}, "target FM radio")
        device_data_groups["fm-radio"] = firmware_array(
            fm_radio["firmware"],
            "target FM radio firmware",
        )
    if "lte_calibration" in config:
        lte = exact_table(config.pop("lte_calibration"), {"firmware"}, "target LTE calibration")
        device_data_groups["lte-calibration"] = firmware_array(
            lte["firmware"],
            "target LTE calibration firmware",
        )
    if "modem_dsp" in config:
        modem = exact_table(config.pop("modem_dsp"), {"firmware"}, "target modem DSP")
        device_data_groups["modem-dsp"] = firmware_array(
            modem["firmware"],
            "target modem DSP firmware",
        )
    if "mocord" in config:
        mocord = exact_table(config.pop("mocord"), {"firmware"}, "target mocord host")
        device_data_groups["mocord"] = firmware_array(
            mocord["firmware"],
            "target mocord host firmware",
        )
    if "wcn_firmware" in config:
        device_data_groups["wcn-firmware"] = wcn_firmware_declaration(config.pop("wcn_firmware"))
    if device_data_groups:
        device_data = config.get("device_data")
        if not isinstance(device_data, dict) or set(device_data) not in (
            {"parser"},
            {"parser", "required_groups"},
            {"parser", "fitted_prefix"},
            {"parser", "fitted_prefix", "required_groups"},
            {"originals_parser"},
            {"originals_parser", "required_groups"},
            {"parser", "originals_parser"},
            {"parser", "originals_parser", "required_groups"},
        ):
            fail(
                "target device_data requires one parser with optional required_groups "
                "and fitted_prefix for NAND"
            )
        parsers = {}
        for field in ("parser", "originals_parser"):
            if field not in device_data:
                continue
            name = f"target device_data {field}"
            validate_path = basename_value if "fitted_prefix" in device_data else relative_value
            parser = validate_path(device_data[field], name)
            if not parser.endswith(".py"):
                fail(f"{name} must be a Python filename")
            parsers[field] = parser
        if len(parsers) == 2 and "nand" not in config:
            fail("target device_data requires one parser unless NAND is declared")
        if "fitted_prefix" in device_data:
            prefix = basename_value(
                device_data["fitted_prefix"], "target device_data fitted_prefix"
            )
            if VALUE_NAME.fullmatch(prefix) is None:
                fail("target device_data fitted_prefix must be a filename prefix")
            fitted_groups = {"bluetooth", "audio-profile", "fm-radio"}
            extra_fitted = {"lte-calibration", "modem-dsp", "mocord"}
            if (
                "nand" not in config
                or not fitted_groups <= set(device_data_groups)
                or not set(device_data_groups) <= fitted_groups | extra_fitted
            ):
                fail("target fitted preparation requires NAND and the fitted groups")
        required = device_data.get("required_groups", list(device_data_groups))
        if (
            not isinstance(required, list)
            or any(
                not isinstance(group, str) or group not in device_data_groups for group in required
            )
            or len(set(required)) != len(required)
        ):
            fail("target device_data required_groups must name unique declared groups")
        if "emmc" in config and "originals_parser" not in parsers:
            fail("eMMC preparation requires a named-original parser")
        config["device_data"] = {
            **device_data,
            **parsers,
            "groups": device_data_groups,
            "required_groups": required,
        }
    elif "device_data" in config:
        fail("target device_data requires a declared parser group")
    else:
        config["device_data"] = {"groups": device_data_groups}
    config["rootfs"] = {
        "base_packages": target_rootfs_packages,
        "packages": selected_profile["rootfs"]["packages"],
    }
    config["applications"] = selected_profile["rootfs"]["applications"]
    config["profile"] = profile
    config["build_type"] = build_type
    platform_bootstrap = platform["bootstrap"]
    platform_runtime = platform["runtime"]
    system_card = selected_profile["linux"]["root"]["kind"] == "external"
    config["bootstrap"] = {
        **manifest.resolve_bootstrap(target, bootstrap, platform_bootstrap, selected_profile),
        "backend": platform_bootstrap["backend"],
        "kind": selected_profile["bootstrap"]["kind"],
        "record_prefix": bootstrap["record_prefix"],
        "toolchain": platform_bootstrap["toolchain"],
        "initramfs_delivery": "none" if system_card else "external",
    }
    for key in ("uboot", "fit", "layout", "storage", "image"):
        config[key] = selected_profile[key]
    config["loader_assets"], platform_runtime_fields = manifest.resolve_runtime(
        config, platform_runtime, system_card=system_card, root=source_root
    )
    config["runtime"] = {
        **platform_runtime_fields,
        "usb": platform_runtime["usb"],
        "transport": selected_profile["runtime"]["transport"],
        "runnable": selected_profile["runtime"]["runnable"],
    }
    return config
