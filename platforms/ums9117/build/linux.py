# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded from the platform's build sources, not a package.
"""UMS9117 Linux manifest selections and generated device-tree inputs."""

from __future__ import annotations

import json
import struct
from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    from collections.abc import Mapping
    from pathlib import Path
    from typing import Literal, TypedDict

    class LinuxNand(TypedDict):
        """Board selections for the generated read-only NAND node."""

        interface: Literal["spi", "parallel"]


_SPDX_TAG = "SPDX" + "-License-Identifier"
NAND_READER_SOURCES = (
    "drivers/memory/ums9117/ums9117-nandc-ro.c",
    "drivers/memory/ums9117/ums9117-nandc-chip.c",
    "drivers/memory/ums9117/ums9117-nandc-chip.h",
    "drivers/memory/ums9117/ums9117-nandc-feature.c",
    "drivers/memory/ums9117/ums9117-nandc-feature.h",
    "include/linux/soc/ums9117/mmio.h",
)


def nand_acquisition_tree(dtb: Path) -> dict[str, dict[str, str]]:
    """Select effective NAND reader resources without incidental phandle values."""
    from fplinux_cli.build.device_tree import (  # noqa: PLC0415 -- build-only dependencies.
        DeviceTreeError,
        all_path_properties,
        parse_nul_string_list,
    )

    nodes = all_path_properties(dtb)
    readers = [
        path
        for path, properties in nodes.items()
        if "compatible" in properties
        and {
            "fplinux,ums9117-nandc-ro",
            "fplinux,ums9117-nandc-parallel-id",
            "fplinux,ums9117-nandc-parallel-ro",
        }.intersection(parse_nul_string_list(properties["compatible"], f"{path} compatible"))
    ]
    if len(readers) != 1:
        message = "NAND acquisition requires exactly one compiled reader node"
        raise DeviceTreeError(message)
    reader = readers[0]
    reference = nodes[reader].get("sprd,aon-apb", b"")
    if len(reference) != 4:
        message = "NAND reader sprd,aon-apb must contain one phandle"
        raise DeviceTreeError(message)
    phandle = struct.unpack(">I", reference)[0]
    referenced = [
        path
        for path, properties in nodes.items()
        if any(properties.get(name) == reference for name in ("phandle", "linux,phandle"))
    ]
    if phandle == 0 or len(referenced) != 1:
        message = "NAND reader sprd,aon-apb does not identify one syscon"
        raise DeviceTreeError(message)
    syscon = referenced[0]
    selected: dict[str, dict[str, str]] = {}
    bus_properties = {"#address-cells", "#size-cells", "ranges", "dma-ranges", "status"}
    for path in (reader, syscon):
        selected[path] = {
            name: value.hex()
            for name, value in nodes[path].items()
            if name not in {"phandle", "linux,phandle", "sprd,aon-apb"}
        }
        ancestor = path.rpartition("/")[0] or "/"
        while True:
            selected.setdefault(
                ancestor,
                {
                    name: value.hex()
                    for name, value in nodes[ancestor].items()
                    if name in bus_properties
                },
            )
            if ancestor == "/":
                break
            ancestor = ancestor.rpartition("/")[0] or "/"
    selected[reader]["sprd,aon-apb"] = syscon
    return selected


def linux_nand_policy(nand: object, linux: Mapping[str, Any]) -> LinuxNand | None:
    """Resolve only the NAND fields that can affect the board's device tree."""
    from fplinux_cli.common import fail  # noqa: PLC0415
    from fplinux_cli.device_data.nand_geometry import nand_interface  # noqa: PLC0415

    if "nand_expected_id" in linux:
        fail("target linux nand_expected_id is not supported")
    if nand is None:
        return None
    if not isinstance(nand, dict):
        fail("target nand must be a table")
    interface = nand_interface(nand)
    if "interface" in nand and nand["interface"] != interface:
        fail("target nand interface must be spi or parallel")
    return {"interface": interface}


def peer_linux_inputs(raw: dict[str, Any], config: dict[str, Any]) -> None:
    """Normalize only firmware declarations used by the Linux projection."""
    from fplinux_cli.manifests.values import exact_table, firmware_array  # noqa: PLC0415

    if "bluetooth" not in raw:
        return
    bluetooth = exact_table(raw["bluetooth"], {"firmware"}, "target bluetooth")
    groups = {
        "bluetooth": firmware_array(
            bluetooth["firmware"], "target bluetooth firmware", size_required=False
        )
    }
    if "fm_radio" in raw:
        fm = exact_table(raw["fm_radio"], {"firmware"}, "target FM radio")
        groups["fm-radio"] = firmware_array(fm["firmware"], "target FM radio firmware")
    config["device_data"] = {"groups": groups}


def audio_policy(profile: object) -> dict[str, Any]:
    """Require declared outputs whenever this platform has an audio profile."""
    from fplinux_cli.manifests.audio import audio_policy_from_profile  # noqa: PLC0415

    return audio_policy_from_profile(profile, require_outputs=profile is not None)


def _nand_dtsi(nand: LinuxNand) -> bytes:
    """Project the selected read-only reader."""
    lines = ['#include "ums9117-nand-readonly.dtsi"']
    if nand["interface"] == "spi":
        compatible = "fplinux,ums9117-nandc-ro"
        lines.append('#include "ums9117-nand-spi-pinconf.dtsi"')
    else:
        compatible = "fplinux,ums9117-nandc-parallel-ro"
    lines.extend(["", "&nandc {", f'\tcompatible = "{compatible}";'])
    lines.extend(["};", ""])
    return "\n".join(lines).encode("ascii")


def _audio_policy_dtsi(policy: dict[str, Any]) -> bytes:
    """Project the declared audio outputs and topology into DT properties."""
    fields = (
        ("headfree_headphones_only", "fplinux,headfree-headphones-only"),
        ("speaker_from_headphones", "fplinux,headphone-fed-speaker"),
        ("speaker_vibration", "fplinux,speaker-vibration"),
    )
    outputs = policy["outputs"]
    mask = (1 if "headphones" in outputs else 0) | (2 if "speaker" in outputs else 0)
    properties = f"\tfplinux,audio-outputs = <{mask}>;\n" if mask else ""
    properties += "".join(
        f"\t{property_name};\n" for field, property_name in fields if policy[field]
    )
    return (f"// {_SPDX_TAG}: GPL-2.0-only\n" + "&audio {\n" + properties + "};\n").encode("ascii")


def _cm4_firmware_dtsi(groups: dict[str, list[dict[str, Any]]]) -> bytes:
    """Select firmware by the declared source roles, not manifest array order."""
    from fplinux_cli.common import fail  # noqa: PLC0415

    bluetooth = groups["bluetooth"]
    roles = ("-cm4.bin", "-bt-config.bin", "-bt-sprd.bin", "-bt-rf-config.bin")
    destinations = []
    for role in roles:
        matches = [item["destination"] for item in bluetooth if item["source"].endswith(role)]
        if len(matches) != 1:
            fail(f"target bluetooth firmware requires exactly one {role} source")
        destinations.append(matches[0])
    if len(bluetooth) != len(roles):
        fail("target bluetooth firmware contains an unknown CM4 source")
    fm = groups.get("fm-radio", [])
    if len(fm) != 1 or not fm[0]["source"].endswith("-fm-config.bin"):
        fail("target FM radio firmware requires exactly one -fm-config.bin source")
    firmware = ",\n\t\t\t".join(json.dumps(name, ensure_ascii=False) for name in destinations)
    fm_name = json.dumps(fm[0]["destination"], ensure_ascii=False)
    return (
        f"&bluetooth {{\n\tfirmware-name = {firmware};\n"
        f"\tfplinux,fm-config-name = {fm_name};\n}};\n"
    ).encode()


def generated_linux_files(
    target: str, target_config: dict[str, Any], *, dts_directory: str
) -> dict[str, bytes]:
    """Project UMS9117 audio, NAND and firmware declarations."""
    generated = {
        f"{dts_directory}/fplinux-{target}-audio-policy.dtsi": _audio_policy_dtsi(
            target_config["audio_policy"]
        ),
    }
    nand = target_config["linux"].get("nand")
    if nand is not None:
        generated[f"{dts_directory}/fplinux-{target}-nand.dtsi"] = _nand_dtsi(nand)
    groups = target_config.get("device_data", {}).get("groups", {})
    if "bluetooth" in groups:
        generated[f"{dts_directory}/fplinux-{target}-bluetooth.dtsi"] = _cm4_firmware_dtsi(groups)
    return generated
