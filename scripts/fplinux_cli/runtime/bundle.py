# SPDX-License-Identifier: GPL-2.0-only
"""Admit one immutable bundle and its selected runtime closure."""

from __future__ import annotations

import hashlib
import importlib.util
import json
import os
import re
import stat
import sys
from copy import deepcopy
from dataclasses import dataclass, replace
from importlib import import_module
from pathlib import Path, PurePosixPath
from typing import TYPE_CHECKING, Any, NoReturn

from fplinux_cli.artifacts.build_manifest import BUILD_MANIFEST_FIELDS
from fplinux_cli.artifacts.release_identity import RELEASE_FIELDS, require_release_version
from fplinux_cli.common import canonical_json_bytes, sha256_file
from fplinux_cli.device_data.nand_geometry import validate_nand_declaration
from fplinux_cli.runtime.ssh.errors import fail as ssh_fail

if TYPE_CHECKING:
    from types import ModuleType

    from fplinux_cli.runtime.windows.bundle import WindowsBundle

IDENTITY_PATH = "scripts/fplinux_cli/manifests/identity.py"
SSH_HELPER_PATH = "scripts/fplinux_cli/runtime/ssh/transport.py"
EVENTS_HELPER_PATH = "scripts/fplinux_cli/runtime/events.py"
SUPPORTED_PYTHON = ((3, 14), (3, 15))
MICROSD_BOOT_PROFILE = "microsd-uboot"


@dataclass(frozen=True)
class ValidatedBundle:
    """One admitted runtime closure and the identities reused by its host operations."""

    root: Path
    runtime: dict[str, Any]
    generation: str
    device_identity: str
    windows: WindowsBundle | None


def service_bundle(admitted: ValidatedBundle) -> ValidatedBundle:
    """Select the admitted reader payload without changing the user runtime manifest."""
    runtime = deepcopy(admitted.runtime)
    service = runtime["service"]
    if service is None:
        fail("This runtime has no service RAM image")
    adapter = runtime["adapter"]
    if service["regions"] is not None:
        adapter["regions"] = service["regions"]
    elif "regions" in adapter:
        fail("The service image is missing its upload regions")
    runtime["image"] = service["image"]
    runtime["personalization"] = service["personalization"]
    windows = admitted.windows
    if windows is not None:
        windows = replace(windows, runtime=runtime, device_identity=service["device_identity"])
        validate_windows_runtime = getattr(windows.adapter, "validate_windows_runtime", None)
        if not callable(validate_windows_runtime):
            fail("This platform has no Windows RAM loader")
        validate_windows_runtime(runtime, image=admitted.root / service["image"])
    return replace(
        admitted, runtime=runtime, device_identity=service["device_identity"], windows=windows
    )


def fail(message: str) -> NoReturn:
    """Stop before invoking the platform adapter."""
    raise SystemExit(f"fplinux run: {message}")


def identity_module() -> ModuleType:
    """Use the canonical identity implementation in the delivered closure."""
    from fplinux_cli.manifests import identity  # noqa: PLC0415

    return identity


def adapter_path(runtime: dict[str, Any]) -> str:
    """Select the adapter from the admitted platform identity."""
    identity = runtime.get("identity")
    platform_identity = identity.get("platform") if isinstance(identity, dict) else None
    platform = platform_identity.get("name") if isinstance(platform_identity, dict) else None
    if not isinstance(platform, str) or re.fullmatch(r"[a-z0-9][a-z0-9-]*", platform) is None:
        fail("runtime platform name must be a normalized basename")
    return f"platforms/{platform}/host/adapter.py"


def boots_system_card(runtime: dict[str, Any]) -> bool:
    """Identify the boot runtime that loads the system installed on a microSD."""
    return runtime.get("profile") == MICROSD_BOOT_PROFILE


def validate_runtime_identity(runtime: dict[str, Any]) -> dict[str, Any]:
    """Normalize identity only after the caller verifies the helper bytes."""
    module = identity_module()
    if getattr(module, "RUNTIME_IDENTITY_PATH", None) != IDENTITY_PATH:
        fail("runner identity path differs from the shared contract")
    try:
        runtime["identity"] = module.validate_runtime_identity(runtime.get("identity"))
    except ValueError as error:
        fail(str(error))
    return runtime


def digest(path: Path) -> str:
    """Return a file SHA-256 digest."""
    try:
        with path.open("rb") as stream:
            return hashlib.file_digest(stream, "sha256").hexdigest()
    except OSError as error:
        fail(str(error))


def require_object(value: object, keys: set[str], name: str) -> dict[str, Any]:
    """Validate an exact-key JSON object."""
    if not isinstance(value, dict) or set(value) != keys:
        fail(f"{name} must contain exactly: {', '.join(sorted(keys))}")
    return value


def require_string(value: object, name: str) -> str:
    """Validate a non-empty string."""
    if not isinstance(value, str) or not value:
        fail(f"{name} must be a non-empty string")
    return value


def require_transport(value: object) -> str:
    """Validate the one host-side transport contract for this bundle."""
    transport = require_string(value, "runtime transport")
    if transport != "usb-ncm":
        fail("runtime transport must be usb-ncm")
    return transport


def require_optional_profile(value: object) -> str | None:
    """Validate the selected profile identity without inventing a default."""
    if value is None:
        return None
    profile = require_string(value, "runtime profile")
    if profile != "microsd-uboot":
        fail(f"unsupported runtime profile: {profile}")
    return profile


def relative_name(value: object, name: str) -> str:
    """Validate a normalized bundle-relative path."""
    text = require_string(value, name)
    path = PurePosixPath(text)
    if path.is_absolute() or ".." in path.parts or path.as_posix() != text:
        fail(f"{name} must be a normalized relative path")
    return text


def require_integer(
    table: dict[str, Any],
    key: str,
    name: str,
    *,
    bounds: tuple[int, int],
    alignment: int = 1,
) -> int:
    """Validate a bounded integer field."""
    value = table.get(key)
    minimum, maximum = bounds
    if type(value) is not int or not minimum <= value <= maximum:
        fail(f"{name} must be an integer in {minimum}..{maximum}")
    if value % alignment:
        fail(f"{name} must be aligned to {alignment} bytes")
    return value


def validate_usb(value: object, name: str) -> dict[str, Any]:
    """Validate USB identity and timeout metadata."""
    device = require_object(value, {"vendor_id", "product_id", "wait_seconds"}, name)
    return {
        "vendor_id": require_integer(device, "vendor_id", f"{name} vendor_id", bounds=(0, 0xFFFF)),
        "product_id": require_integer(
            device,
            "product_id",
            f"{name} product_id",
            bounds=(0, 0xFFFF),
        ),
        "wait_seconds": require_integer(
            device,
            "wait_seconds",
            f"{name} wait_seconds",
            bounds=(1, 3600),
        ),
    }


def validate_path_table(value: object, name: str) -> dict[str, str]:
    """Validate a non-empty role-to-path table."""
    if not isinstance(value, dict) or not value:
        fail(f"{name} must be a non-empty object")
    result: dict[str, str] = {}
    for role, path in value.items():
        if not isinstance(role, str) or not role:
            fail(f"{name} role must be a non-empty string")
        result[role] = relative_name(path, f"{name} {role}")
    if len(set(result.values())) != len(result):
        fail(f"{name} paths must be unique")
    return result


def validate_personalization(value: object, name: str) -> dict[str, int | str]:
    """Admit one independently linked payload's fixed-width session slot."""
    descriptor = require_object(value, {"offset", "bytes", "template_sha256"}, name)
    offset = require_integer(
        descriptor, "offset", f"{name} offset", bounds=(512, 0xFFFFFFFF), alignment=64
    )
    size = require_integer(descriptor, "bytes", f"{name} bytes", bounds=(512, 512))
    template_hash = require_recipe(descriptor.get("template_sha256"), f"{name} template_sha256")
    return {"offset": offset, "bytes": size, "template_sha256": template_hash}


def validate_service(value: object) -> dict[str, Any] | None:
    """Admit the independently built service image and its causal receipts."""
    if value is None:
        return None
    service = require_object(
        value,
        {
            "image",
            "personalization",
            "regions",
            "device_identity",
            "rootfs_receipt",
            "kbuild_receipt",
        },
        "runtime service",
    )
    service["image"] = relative_name(service["image"], "runtime service image")
    if service["image"] != "service/ramboot.bin":
        fail("runtime service image must use the service payload path")
    service["personalization"] = validate_personalization(
        service["personalization"], "runtime service personalization"
    )
    require_recipe(service["device_identity"], "runtime service device identity")
    for field in ("rootfs_receipt", "kbuild_receipt"):
        receipt = require_object(service[field], {"recipe", "sha256"}, f"service {field}")
        require_recipe(receipt["recipe"], f"service {field} recipe")
        require_recipe(receipt["sha256"], f"service {field} sha256")
    regions = service["regions"]
    if regions is not None:
        if not isinstance(regions, dict) or not regions:
            fail("runtime service regions must be a non-empty object or null")
        for name, region in regions.items():
            if not isinstance(name, str) or not name:
                fail("runtime service region name must be a non-empty string")
            entry = require_object(region, {"offset", "size", "load_address"}, f"service {name}")
            require_integer(entry, "offset", f"service {name} offset", bounds=(0, 0xFFFFFFFF))
            require_integer(entry, "size", f"service {name} size", bounds=(1, 0xFFFFFFFF))
            require_integer(
                entry, "load_address", f"service {name} address", bounds=(1, 0xFFFFFFFF)
            )
    return service


def load_runtime_manifest(path: Path) -> dict[str, Any]:
    """Load and validate the generic runtime contract."""
    require_file(path)
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        fail(f"runtime manifest is invalid: {error}")
    root = require_object(
        document,
        {
            "target",
            "profile",
            "build_type",
            "identity",
            "transport",
            "image",
            "service",
            "personalization",
            "addresses",
            "usb",
            "assets",
            "adapter",
            "adapter_dependencies",
            "host_tools",
            "nand",
            "emmc",
            "device_data",
            "sha256",
        }
        | RELEASE_FIELDS,
        "runtime manifest",
    )
    root["target"] = require_string(root.get("target"), "runtime target")
    root["profile"] = require_optional_profile(root.get("profile"))
    if root.get("build_type") not in ("release", "debug"):
        fail("runtime build type must be release or debug")
    root["release_id"] = require_string(root["release_id"], "runtime release ID")
    root["release_version"] = require_release_version(root["release_version"])
    if root["source_commit"] is not None:
        root["source_commit"] = require_string(root["source_commit"], "runtime source commit")
    root["source_snapshot"] = require_string(root["source_snapshot"], "runtime source snapshot")
    if not isinstance(root.get("identity"), dict):
        fail("runtime identity must be an object")
    root["transport"] = require_transport(root.get("transport"))
    root["image"] = relative_name(root.get("image"), "runtime image")

    root["personalization"] = validate_personalization(
        root.get("personalization"), "runtime personalization"
    )
    root["service"] = validate_service(root["service"])
    if boots_system_card(root) != (root["service"] is None):
        fail("RAM runtimes require a service image and system-card runtimes must not contain one")
    if root["service"] is not None and root["service"]["image"] == root["image"]:
        fail("runtime service image must be distinct from the user image")

    addresses = require_object(root.get("addresses"), {"fdl1", "payload"}, "addresses")
    root["addresses"] = {
        "fdl1": require_integer(
            addresses,
            "fdl1",
            "FDL1 address",
            bounds=(0, 0xFFFFFFFF),
            alignment=4,
        ),
        "payload": require_integer(
            addresses,
            "payload",
            "payload address",
            bounds=(0, 0xFFFFFFFF),
            alignment=4,
        ),
    }
    usb = require_object(root.get("usb"), {"bootrom", "linux_gadget"}, "USB metadata")
    root["usb"] = {
        "bootrom": validate_usb(usb.get("bootrom"), "bootrom USB"),
        "linux_gadget": validate_usb(usb.get("linux_gadget"), "linux_gadget USB"),
    }
    root["assets"] = validate_path_table(root.get("assets"), "runtime assets")
    root["host_tools"] = validate_path_table(root.get("host_tools"), "runtime host tools")
    if not isinstance(root.get("adapter"), dict):
        fail("runtime adapter must be an object")
    selected_adapter = adapter_path(root)
    root["nand"] = validate_nand(root["nand"])
    root["emmc"] = validate_emmc(root["emmc"])
    if root["nand"] is not None and root["emmc"] is not None:
        fail("runtime must select one physical phone-data reader")

    root["device_data"] = validate_device_data(root["device_data"])
    if (
        root["device_data"] is not None
        and root["identity"]["platform"]["name"] == "ums9117"
        and "audio-profile" in root["device_data"]["groups"]
        and not root["device_data"]["audio_policy"]["outputs"]
    ):
        fail("runtime UMS9117 audio-profile requires declared outputs")
    if root["device_data"] is not None and root["nand"] is None and root["emmc"] is None:
        fail("runtime preparation requires a declared physical reader")
    if boots_system_card(root) and root["device_data"] is not None:
        fail("The system-card runtime must read its phone data from the card")
    if root["device_data"] is not None and root["nand"] is not None:
        has_ecc = "ecc_format" in root["nand"]
        has_module = root["device_data"]["ecc_module"] is not None
        has_tool = "nand_ecc" in root["host_tools"]
        if has_ecc != has_module or has_ecc != has_tool:
            fail("runtime NAND preparation requires its declared ECC module and host tool")
    expected_paths = {
        root["image"],
        "fplinux.py",
        "scripts/fplinux_cli/fdt.py",
        selected_adapter,
        IDENTITY_PATH,
        *root["assets"].values(),
        *root["host_tools"].values(),
        SSH_HELPER_PATH,
        EVENTS_HELPER_PATH,
        *(
            f"scripts/fplinux_cli/runtime/ssh/{name}.py"
            for name in ("__init__", "commands", "errors", "material", "session", "transfer")
        ),
        *(
            f"scripts/fplinux_cli/runtime/{name}.py"
            for name in ("cli", "workflow", "bundle", "boot", "phone_data")
        ),
    }
    if root["service"] is not None:
        expected_paths.add(root["service"]["image"])
    dependencies = root["adapter_dependencies"]
    if not isinstance(dependencies, list):
        fail("runtime adapter dependencies must be a list")
    dependencies = [relative_name(path, "runtime adapter dependency") for path in dependencies]
    if len(set(dependencies)) != len(dependencies):
        fail("runtime adapter dependencies must be unique")
    root["adapter_dependencies"] = dependencies
    expected_paths.update(dependencies)
    if root["device_data"] is not None:
        for field in ("parser", "originals_parser", "ecc_module"):
            if root["device_data"][field] is not None:
                expected_paths.add(root["device_data"][field])
    if root["emmc"] is not None:
        expected_paths.update(
            {
                "scripts/fplinux_cli/device_data/emmc.py",
                "scripts/fplinux_cli/runtime/emmc_files.py",
                "scripts/fplinux_cli/runtime/emmc-files/collect.sh",
            }
        )
        if root["device_data"] is not None:
            if root["device_data"]["originals_parser"] is None:
                fail("runtime eMMC preparation requires an originals_parser")
            if root["device_data"]["ecc_module"] is not None:
                fail("runtime eMMC preparation cannot use NAND ECC")
    hashes = root.get("sha256")
    if not isinstance(hashes, dict) or not expected_paths.issubset(hashes):
        fail("runtime hashes do not include the required runtime closure")
    for relative, value in hashes.items():
        relative_name(relative, "runtime hash path")
        if (
            not isinstance(value, str)
            or len(value) != 64
            or any(character not in "0123456789abcdef" for character in value)
        ):
            fail(f"runtime hash for {relative} must be a lowercase SHA-256 digest")
    return root


def validate_device_data(value: object) -> dict[str, Any] | None:
    """Admit the exact preparation inputs delivered for this bundle."""
    if value is None:
        return None
    from fplinux_cli.manifests.audio import validate_audio_policy  # noqa: PLC0415

    descriptor = require_object(
        value,
        {
            "parser",
            "originals_parser",
            "groups",
            "required_groups",
            "audio_policy",
            "ecc_module",
            "preparation_recipe",
            "fitted",
            "marlin2_features",
        },
        "device data",
    )
    require_recipe(descriptor["preparation_recipe"], "device data preparation_recipe")
    if type(descriptor["fitted"]) is not bool:
        fail("device data fitted must be a boolean")
    for field in ("parser", "originals_parser", "ecc_module"):
        if descriptor[field] is not None:
            descriptor[field] = relative_name(descriptor[field], f"device data {field}")
    if descriptor["fitted"] and descriptor["parser"] is None:
        fail("fitted device data requires a parser")
    descriptor["audio_policy"] = validate_audio_policy(descriptor["audio_policy"])
    if not isinstance(descriptor["groups"], dict) or not descriptor["groups"]:
        fail("device data groups must be a non-empty object")
    features = descriptor["marlin2_features"]
    if features is not None and (
        type(features) is not int or features & ~0xE or "wcn-firmware" not in descriptor["groups"]
    ):
        fail("device data marlin2_features requires a valid radio mask and WCN firmware group")
    for group, entries in descriptor["groups"].items():
        if not isinstance(group, str) or not group or not isinstance(entries, list):
            fail("device data groups must contain named file lists")
        for entry in entries:
            if not isinstance(entry, dict) or not {"source", "destination"}.issubset(entry):
                fail(f"device data group {group} contains an invalid file")
            relative_name(entry["source"], f"device data {group} source")
            relative_name(entry["destination"], f"device data {group} destination")
    required = descriptor["required_groups"]
    has_parser = descriptor["parser"] is not None or descriptor["originals_parser"] is not None
    if (
        not isinstance(required, list)
        or (not required and not has_parser)
        or any(
            not isinstance(group, str) or group not in descriptor["groups"] for group in required
        )
        or len(set(required)) != len(required)
    ):
        fail("device data required_groups must name unique declared groups")
    return descriptor


def validate_emmc(value: object) -> dict[str, Any] | None:
    """Admit one whole internal MMC card and the shared selected-original contract."""
    if value is None:
        return None
    reader = require_object(value, {"raw_device", "files", "acquisition_recipe"}, "runtime eMMC")
    if (
        not isinstance(reader["raw_device"], str)
        or re.fullmatch(r"/dev/mmcblk[0-9]+", reader["raw_device"]) is None
    ):
        fail("runtime eMMC raw_device must name a whole /dev/mmcblkN card")
    require_recipe(reader["acquisition_recipe"], "runtime eMMC acquisition_recipe")
    return reader


def validate_nand(value: object) -> dict[str, Any] | None:
    """Admit the read-only reader contract even when no preparation is required."""
    if value is None:
        return None
    if not isinstance(value, dict):
        fail("runtime NAND reader must be an object")
    require_recipe(value.get("acquisition_recipe"), "runtime NAND acquisition_recipe")
    declaration = {key: member for key, member in value.items() if key != "acquisition_recipe"}
    try:
        validate_nand_declaration(declaration, name="runtime NAND")
    except ValueError as error:
        fail(str(error))
    return value


def validate_admitted_adapter(bundle: Path, runtime: dict[str, Any]) -> None:
    """Check the sealed adapter's dependencies and reader support before host operations."""
    adapter = load_adapter(bundle / adapter_path(runtime))
    dependencies = getattr(adapter, "runtime_dependencies", None)
    validate_reader = getattr(adapter, "validate_runtime_reader", None)
    if not callable(dependencies) or not callable(validate_reader):
        fail("platform adapter does not declare runtime dependencies and reader support")
    descriptor = runtime["device_data"]
    groups = descriptor["groups"].keys() if descriptor is not None else ()
    fitted = descriptor["fitted"] if descriptor is not None else False
    declared = dependencies(groups, fitted=fitted)
    if not isinstance(declared, dict) or set(declared) != {"runtime", "preparation"}:
        fail("platform adapter has an invalid runtime dependency declaration")
    if not all(isinstance(declared[role], tuple) for role in ("runtime", "preparation")):
        fail("platform adapter has an invalid runtime dependency declaration")
    paths = (*declared["runtime"], *declared["preparation"])
    if sorted(paths) != sorted(runtime["adapter_dependencies"]):
        fail("runtime adapter dependencies differ from the platform declaration")
    validate_reader(runtime)
    if runtime["emmc"] is not None:
        emmc = import_module("fplinux_cli.device_data.emmc")
        try:
            emmc.validate_file_selections(runtime["emmc"]["files"])
        except emmc.EmmcError as error:
            fail(str(error))


def require_recipe(value: object, name: str) -> str:
    """Require a content-derived compatibility identity."""
    if not isinstance(value, str) or re.fullmatch(r"[0-9a-f]{64}", value) is None:
        fail(f"{name} must be a lowercase SHA-256 digest")
    return value


def admit_bundle(bundle: Path) -> ValidatedBundle:
    """Reject incomplete or changed content before host setup or USB discovery."""
    windows_archive = (bundle / "windows-host.json").is_file()
    if windows_archive != (os.name == "nt"):
        command = "Run.cmd on Windows" if windows_archive else "Run.sh on Linux"
        fail(f"Open this archive with {command}")
    runtime = load_runtime_manifest(bundle / "runtime-manifest.json")
    if not windows_archive and "60-fplinux.rules" not in runtime["sha256"]:
        fail("runtime hashes do not include the phone USB access rules")
    if windows_archive:
        for name in ("__init__", "host", "bundle", "session", "transport", "boot"):
            relative = f"scripts/fplinux_cli/runtime/windows/{name}.py"
            if relative not in runtime["sha256"]:
                fail(f"runtime hashes omit a delivered Windows runtime file: {relative}")
    for relative, expected in runtime["sha256"].items():
        path = bundle / relative
        require_file(
            path, executable=not windows_archive and relative in runtime["host_tools"].values()
        )
        # The immutable build identity admits the image once, including its size.
        if relative == runtime["image"]:
            continue
        actual = digest(path)
        if actual != expected:
            fail(f"{relative} SHA256 mismatch: expected {expected}, got {actual}")
    runtime = validate_runtime_identity(runtime)
    identity = bundle_identity(bundle, runtime)
    device_identity = build_manifest_device_identity(bundle)
    validate_admitted_adapter(bundle, runtime)
    windows = None
    if windows_archive:
        from fplinux_cli.runtime.windows.bundle import validate_archive  # noqa: PLC0415

        windows = validate_archive(
            bundle,
            runtime,
            generation=identity["bundle_generation"],
            device_identity=device_identity,
        )
    return ValidatedBundle(
        bundle, runtime, identity["bundle_generation"], device_identity, windows
    )


def require_file(path: Path, *, executable: bool = False) -> None:
    """Require a regular, non-symlink file and optionally execute access."""
    if path.is_symlink() or not path.is_file():
        fail(f"required file is missing or invalid: {path}")
    if executable and not os.access(path, os.X_OK):
        fail(f"host tool is not executable: {path}")


def host_preflight() -> None:
    """Reject an unsupported host runtime before any phone operation."""
    version_info = (sys.version_info.major, sys.version_info.minor)
    if version_info not in SUPPORTED_PYTHON:
        version = f"{version_info[0]}.{version_info[1]}"
        fail(f"Python 3.14 or 3.15 is required (found {version})")


def load_module(path: Path, name: str) -> ModuleType:
    """Load one already-hash-verified module from its fixed bundle path."""
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        fail(f"{name} could not be loaded")
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def load_adapter(path: Path) -> ModuleType:
    """Load only the adapter bundled at the fixed platform-adapter path."""
    module = load_module(path, "fplinux_platform_adapter")
    if not callable(getattr(module, "run", None)):
        fail("platform adapter does not expose run(bundle, runtime, session)")
    return module


TARGET_NAME = re.compile(r"[a-z0-9][a-z0-9._-]*")
SHA256 = re.compile(r"[0-9a-f]{64}")


def _regular_file_bytes(path: Path, name: str) -> bytes:
    try:
        metadata = path.lstat()
        data = path.read_bytes()
    except OSError as error:
        ssh_fail(f"cannot read {name}: {error}")
    if not stat.S_ISREG(metadata.st_mode) or stat.S_ISLNK(metadata.st_mode):
        ssh_fail(f"{name} is not a regular file: {path}")
    return data


def _file_record(manifest: dict[str, Any], relative: str) -> dict[str, Any]:
    files = manifest.get("files")
    record = files.get(relative) if isinstance(files, dict) else None
    if (
        not isinstance(record, dict)
        or set(record) != {"mode", "sha256", "size"}
        or type(record.get("mode")) is not int
        or type(record.get("size")) is not int
        or not isinstance(record.get("sha256"), str)
        or SHA256.fullmatch(record["sha256"]) is None
    ):
        ssh_fail(f"build manifest has no valid record for {relative}")
    return record


def bundle_identity(bundle: Path, runtime: dict[str, Any]) -> dict[str, str]:
    """Validate the runtime closure and return its bundle generation."""
    runtime_path = bundle / "runtime-manifest.json"
    runtime_bytes = _regular_file_bytes(runtime_path, "runtime manifest")
    target = runtime.get("target")
    profile = runtime.get("profile")
    build_type = runtime.get("build_type")
    image_relative = runtime.get("image")
    hashes = runtime.get("sha256")
    if (
        not isinstance(target, str)
        or TARGET_NAME.fullmatch(target) is None
        or (
            profile is not None
            and (not isinstance(profile, str) or TARGET_NAME.fullmatch(profile) is None)
        )
        or build_type not in ("release", "debug")
        or not isinstance(image_relative, str)
        or not isinstance(hashes, dict)
    ):
        ssh_fail("runtime manifest does not describe one SSH bundle")
    image_name = PurePosixPath(image_relative)
    if (
        image_name.is_absolute()
        or ".." in image_name.parts
        or image_name.as_posix() != image_relative
    ):
        ssh_fail("runtime image path is not a normalized bundle-relative path")

    manifest_path = bundle / "build-manifest.json"
    manifest_bytes = _regular_file_bytes(manifest_path, "build manifest")
    try:
        manifest = json.loads(manifest_bytes)
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        ssh_fail(f"build manifest is invalid: {error}")
    if (
        not isinstance(manifest, dict)
        or set(manifest) != BUILD_MANIFEST_FIELDS
        or manifest.get("target") != target
        or manifest.get("profile") != profile
        or manifest.get("build_type") != build_type
    ):
        ssh_fail("build manifest does not match the runtime target, profile or build type")
    for field in RELEASE_FIELDS:
        if field not in runtime or manifest[field] != runtime[field]:
            ssh_fail("build manifest does not match the runtime release identity")
    generation = manifest.get("generation")
    if not isinstance(generation, str) or SHA256.fullmatch(generation) is None:
        ssh_fail("build manifest generation is invalid")
    payload = {key: value for key, value in manifest.items() if key != "generation"}
    if hashlib.sha256(canonical_json_bytes(payload)).hexdigest() != generation:
        ssh_fail("build manifest generation does not match its payload")

    image = bundle / image_relative
    runtime_record = _file_record(manifest, "runtime-manifest.json")
    image_record = _file_record(manifest, image_relative)
    if (
        runtime_record["sha256"] != hashlib.sha256(runtime_bytes).hexdigest()
        or runtime_record["size"] != len(runtime_bytes)
        or image_record["sha256"] != sha256_file(image)
        or image_record["size"] != image.stat().st_size
        or hashes.get(image_relative) != image_record["sha256"]
    ):
        ssh_fail("runtime closure differs from its immutable build manifest")
    return {
        "bundle_generation": generation,
    }


def build_manifest_device_identity(bundle: Path) -> str:
    """Read the device identity from an already-validated bundle manifest."""
    data = _regular_file_bytes(bundle / "build-manifest.json", "build manifest")
    try:
        manifest = json.loads(data)
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        ssh_fail(f"build manifest is invalid: {error}")
    device_identity = manifest.get("device_identity") if isinstance(manifest, dict) else None
    if not isinstance(device_identity, str) or SHA256.fullmatch(device_identity) is None:
        ssh_fail("build manifest device identity is invalid")
    return device_identity
