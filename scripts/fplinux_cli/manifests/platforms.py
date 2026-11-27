# SPDX-License-Identifier: GPL-2.0-only
"""Load platform integration and tool recipes."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.common import fail
from fplinux_cli.device_data.nand_geometry import validate_nand_declaration
from fplinux_cli.manifests.identity import BUILD_TYPES, IdentityError, validate_platform_identity
from fplinux_cli.manifests.linux import normalize_linux_integration
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path
from fplinux_cli.manifests.values import (
    TARGET_NAME,
    basename_value,
    exact_table,
    integer_value,
    nonempty_string,
    package_array,
    path_array,
    path_steps,
    relative_value,
    string_array,
    validate_usb,
)

if TYPE_CHECKING:
    from pathlib import Path
    from types import ModuleType


def validate_card_layout(value: object, fields: set[str]) -> dict[str, int]:
    """Validate the platform-owned fields for its removable-media boot path."""
    name = "platform bootstrap card_layout"
    layout = exact_table(value, fields, name)
    return {
        field: integer_value(
            layout[field],
            f"{name} {field}",
            bounds=(1 if field.endswith("_size") else 0, 0xFFFFFFFF),
            alignment=0x1000,
        )
        for field in fields
    }


def validate_platform_runtime(
    value: object,
    *,
    runtime_fields: set[str] | None = None,
    adapter_fields: set[str] | None = None,
) -> dict[str, Any]:
    """Check the USB and wait settings shared by the platform host adapters."""
    runtime = exact_table(value, {"adapter", "usb", *(runtime_fields or ())}, "platform runtime")
    adapter = exact_table(
        runtime["adapter"],
        {"handoff_wait_seconds", "usb_release_wait_seconds", *(adapter_fields or ())},
        "platform runtime adapter",
    )
    integer_value(
        adapter["handoff_wait_seconds"],
        "platform adapter handoff_wait_seconds",
        bounds=(1, 3600),
    )
    integer_value(
        adapter["usb_release_wait_seconds"],
        "platform adapter usb_release_wait_seconds",
        bounds=(1, 300),
    )
    usb = exact_table(runtime["usb"], {"bootrom", "linux_gadget"}, "platform runtime usb")
    validate_usb(usb["bootrom"], "platform runtime bootrom USB")
    validate_usb(usb["linux_gadget"], "platform runtime linux_gadget USB")
    return runtime


def validate_host_tool(value: object, index: int) -> dict[str, Any]:
    """Validate one typed host build recipe."""
    name = f"platform host tools[{index}]"
    if not isinstance(value, dict):
        fail(f"{name} must be a table")
    recipe_type = value.get("type")
    if recipe_type == "make-archive":
        recipe = exact_table(
            value,
            {
                "type",
                "name",
                "source_lock",
                "archive_prefix",
                "source_directory",
                "binary",
                "link",
                "members",
                "copies",
                "patches",
                "self_test",
            },
            name,
        )
        for key in ("name", "source_lock", "archive_prefix", "binary"):
            nonempty_string(recipe.get(key), f"{name} {key}")
        if recipe.get("link") != "static-libusb":
            fail(f"{name} link must be static-libusb")
        relative_value(recipe.get("source_directory"), f"{name} source_directory")
        members = recipe.get("members")
        if not isinstance(members, list) or not members:
            fail(f"{name} members must be a non-empty array")
        for member_index, raw_member in enumerate(members):
            member = exact_table(
                raw_member,
                {"path", "digest_key"},
                f"{name} members[{member_index}]",
            )
            relative_value(member.get("path"), f"{name} member path")
            nonempty_string(member.get("digest_key"), f"{name} member digest_key")
        path_steps(recipe.get("copies"), f"{name} copies")
        path_array(recipe.get("patches"), f"{name} patches", allow_empty=True)
        if type(recipe.get("self_test")) is not bool:
            fail(f"{name} self_test must be a boolean")
        return recipe
    fail(f"{name} has unsupported type: {recipe_type}")
    return {}


def load_platform(platform: str, *, root: Path | None = None) -> dict[str, Any]:
    """Load one exact reusable platform definition."""
    config, _manifest = load_platform_definition(platform, root=root)
    return config


def load_platform_definition(
    platform: str, *, root: Path | None = None
) -> tuple[dict[str, Any], ModuleType]:
    """Load the platform configuration together with its target and boot policy."""
    if TARGET_NAME.fullmatch(platform) is None:
        fail(f"invalid platform name: {platform}")
    source_root = common.ROOT if root is None else root
    path = source_root / "platforms" / platform / "platform.toml"
    if path.is_symlink() or not path.is_file():
        fail(f"unknown platform: {platform}")
    raw = common.load_toml(path)
    manifest = load_platform_module(platform_module_path(source_root, platform, "manifest"))
    config = exact_table(
        raw,
        {
            "identity",
            "rootfs",
            "bundle",
            "linux",
            "bootstrap",
            "runtime",
            "host",
            *(manifest.PLATFORM_OPTIONAL_FIELDS & raw.keys()),
        },
        f"platform {platform}",
    )
    try:
        config["identity"] = validate_platform_identity(
            config.get("identity"), f"platform {platform} identity"
        )
    except IdentityError as error:
        fail(str(error))

    raw_rootfs = config["rootfs"]
    rootfs_fields = {"packages"}
    if isinstance(raw_rootfs, dict):
        rootfs_fields.update(
            {"card_packages", "shared_ram", "bluetooth_firmware_group"} & raw_rootfs.keys()
        )
    rootfs = exact_table(raw_rootfs, rootfs_fields, "platform rootfs")
    package_array(rootfs.get("packages"), "platform rootfs packages")
    if "card_packages" in rootfs:
        package_array(rootfs["card_packages"], "platform rootfs card_packages")
    if "shared_ram" in rootfs and type(rootfs["shared_ram"]) is not bool:
        fail("platform rootfs shared_ram must be a boolean")
    if "bluetooth_firmware_group" in rootfs:
        basename_value(
            rootfs["bluetooth_firmware_group"], "platform rootfs bluetooth_firmware_group"
        )
    bundle = exact_table(config.get("bundle"), {"packages"}, "platform bundle")
    package_array(bundle.get("packages"), "platform bundle packages")

    linux = exact_table(
        config.get("linux"),
        {
            "source_lock",
            "defconfig",
            "build_types",
            "arch",
            "cross_compile",
            "analysis_cross_compile",
            "config_script",
            "image_output",
            "dtb_output_directory",
            "dts_directory",
            "platform_identity_header",
            "dt_config_checks",
            *(
                {"nand_raw_device"}
                if isinstance(config.get("linux"), dict) and "nand_raw_device" in config["linux"]
                else set()
            ),
            "targets",
            "patches",
            "overlay",
            "copies",
            "appends",
        },
        "platform linux",
    )
    for key in ("source_lock", "arch", "cross_compile", "analysis_cross_compile"):
        nonempty_string(linux.get(key), f"platform linux {key}")
    if "nand_raw_device" in linux:
        try:
            validate_nand_declaration(
                {"raw_device": linux["nand_raw_device"]},
                name="platform linux",
            )
        except ValueError as error:
            fail(str(error))
    for key in (
        "defconfig",
        "config_script",
        "image_output",
        "dtb_output_directory",
        "dts_directory",
        "platform_identity_header",
    ):
        relative_value(linux.get(key), f"platform linux {key}")
    string_array(linux.get("targets"), "platform linux targets")
    build_types = exact_table(
        linux.get("build_types"), set(BUILD_TYPES), "platform linux build_types"
    )
    for build_type, fragment in build_types.items():
        relative_value(fragment, f"platform linux build_types {build_type}")
    linux.update(normalize_linux_integration(linux, "platform linux", root=source_root))

    if not isinstance(config["bootstrap"], dict):
        fail("platform bootstrap must be a table")
    manifest.normalize_platform(config)

    host = exact_table(
        config.get("host"),
        {"runtime_tools", "tools"},
        "platform host",
    )
    tools = host.get("tools")
    if not isinstance(tools, list) or not tools:
        fail("platform host tools must be a non-empty array")
    validated_tools = [validate_host_tool(tool, index) for index, tool in enumerate(tools)]
    tool_names = [tool["name"] for tool in validated_tools]
    if len(tool_names) != len(set(tool_names)):
        fail("platform host tool names must be unique")
    runtime_tools = host.get("runtime_tools")
    if not isinstance(runtime_tools, dict) or not runtime_tools:
        fail("platform host runtime_tools must be a non-empty table")
    for role, tool_name in runtime_tools.items():
        nonempty_string(role, "platform host runtime role")
        if tool_name not in tool_names:
            fail(f"platform host runtime role {role} references an unknown tool")

    return config, manifest
