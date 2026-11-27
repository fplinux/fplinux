# SPDX-License-Identifier: GPL-2.0-only
"""Behavioral tests for binary FDT identity verification."""

from __future__ import annotations

import struct
from typing import TYPE_CHECKING, ClassVar

import pytest
from fplinux_cli.build.device_tree import (
    DeviceTreeError,
    exact_path_properties,
    parse_nul_string,
    parse_nul_string_list,
    verify_dtb_kconfig,
    verify_root_bootargs,
    verify_target_identity,
)
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path
from fplinux_cli.manifests.platforms import load_platform

from tests import ROOT
from tests.fdt import binary_tree

if TYPE_CHECKING:
    from pathlib import Path

verify_profile_dtb_layout = load_platform_module(
    platform_module_path(ROOT, "ums9117", "board_dtb")
).verify_profile_dtb_layout


class DeviceTreeKconfigTests:
    """Check compiled USB ownership against independent literal configuration values."""

    checks: ClassVar[tuple[dict[str, str], ...]] = (
        {
            "path": "/soc/usb@20200000",
            "compatible": "sprd,ums9117-musb",
            "config": "CONFIG_USB_MUSB_UMS9117",
        },
        {
            "path": "/soc/usb@20200000",
            "compatible": "fplinux,ums9117-musb-inherited",
            "config": "CONFIG_USB_MUSB_UMS9117",
        },
    )

    @staticmethod
    def usb_tree(compatible: bytes, status: bytes | None = b"okay\0") -> bytes:
        """Encode USB properties using the test-owned FDT format fixture."""
        properties = [("compatible", compatible)]
        if status is not None:
            properties.append(("status", status))
        return binary_tree([], [("soc", [], [("usb@20200000", properties, [])])])

    @pytest.mark.parametrize(
        ("compatible", "symbol"),
        [
            (b"sprd,ums9117-musb\0", "CONFIG_USB_MUSB_UMS9117"),
            (b"fplinux,ums9117-musb-inherited\0", "CONFIG_USB_MUSB_UMS9117"),
        ],
        ids=["cold-owner", "inherited-owner"],
    )
    @pytest.mark.parametrize("value", ["n", "m", None], ids=["disabled", "module", "missing"])
    def test_each_enabled_ownership_path_requires_its_built_in_driver(
        self, compatible: bytes, symbol: str, value: str | None
    ) -> None:
        """Each USB compatible requires the shared built-in driver."""
        tree = self.usb_tree(compatible)
        verify_dtb_kconfig(tree, {symbol: "y"}, self.checks)
        config = {symbol: value} if value is not None else {}
        with pytest.raises(DeviceTreeError, match=f"requires {symbol}=y"):
            verify_dtb_kconfig(tree, config, self.checks)

    def test_disabled_node_needs_no_built_ownership(self) -> None:
        """Disabled USB can remain described while neither ownership path is built."""
        verify_dtb_kconfig(self.usb_tree(b"sprd,ums9117-musb\0", b"disabled\0"), {}, self.checks)

    @pytest.mark.parametrize("status", [None, b"ok\0"], ids=["absent", "ok"])
    def test_absent_or_ok_status_enables_the_node(self, status: bytes | None) -> None:
        """Standard DT availability spellings enforce ownership equally."""
        with pytest.raises(DeviceTreeError, match="requires CONFIG_USB_MUSB_UMS9117=y"):
            verify_dtb_kconfig(self.usb_tree(b"sprd,ums9117-musb\0", status), {}, self.checks)

    def test_enabled_unknown_compatible_is_rejected(self) -> None:
        """An enabled USB node cannot bypass ownership by changing its compatible."""
        with pytest.raises(DeviceTreeError, match="has no declared Kconfig owner"):
            verify_dtb_kconfig(self.usb_tree(b"example,usb\0"), {}, self.checks)

    def test_compatible_fallback_list_preserves_known_owner_requirement(self) -> None:
        """A secondary generic compatible does not replace the platform owner."""
        tree = self.usb_tree(b"sprd,ums9117-musb\0example,generic-musb\0")
        verify_dtb_kconfig(tree, {"CONFIG_USB_MUSB_UMS9117": "y"}, self.checks)
        with pytest.raises(DeviceTreeError, match="requires CONFIG_USB_MUSB_UMS9117=y"):
            verify_dtb_kconfig(tree, {}, self.checks)

    @pytest.mark.parametrize(
        "compatible",
        [b"sprd,ums9117-musb\0", b"fplinux,ums9117-musb-inherited\0"],
        ids=["cold", "inherited"],
    )
    def test_platform_requires_shared_usb_driver(self, compatible: bytes) -> None:
        """The platform policy requires the driver for either enabled USB compatible."""
        tree = binary_tree(
            [],
            [
                (
                    "soc",
                    [],
                    [
                        ("usb@20200000", [("compatible", compatible)], []),
                        ("keypad@40250000", [("status", b"disabled\0")], []),
                        ("mmc@20300000", [("status", b"disabled\0")], []),
                    ],
                )
            ],
        )
        checks = load_platform("ums9117")["linux"]["dt_config_checks"]
        verify_dtb_kconfig(tree, {"CONFIG_USB_MUSB_UMS9117": "y"}, checks)
        with pytest.raises(DeviceTreeError, match="CONFIG_USB_MUSB_UMS9117=y"):
            verify_dtb_kconfig(tree, {}, checks)


class DeviceTreePropertyKconfigTests:
    """Validate keypad ownership with independently encoded DT properties."""

    @staticmethod
    @pytest.mark.parametrize("has_aux_key", [False, True], ids=["without-aux", "with-aux"])
    def test_platform_requirements_cover_keypad_with_or_without_aux_key(
        *, has_aux_key: bool
    ) -> None:
        """The platform requires the keypad driver whether the auxiliary GPIO exists or not."""
        keypad_properties = [("compatible", b"sprd,ums9117-keypad\0")]
        if has_aux_key:
            keypad_properties.append(("eic9-gpios", struct.pack(">III", 1, 9, 0)))
        tree = binary_tree(
            [],
            [
                (
                    "soc",
                    [],
                    [
                        ("usb@20200000", [("compatible", b"sprd,ums9117-musb\0")], []),
                        (
                            "mmc@20300000",
                            [("compatible", b"sprd,ums9117-sdhci\0"), ("status", b"disabled\0")],
                            [],
                        ),
                        (
                            "keypad@40250000",
                            keypad_properties,
                            [],
                        ),
                    ],
                ),
            ],
        )
        checks = load_platform("ums9117")["linux"]["dt_config_checks"]
        verify_dtb_kconfig(
            tree, {"CONFIG_USB_MUSB_UMS9117": "y", "CONFIG_KEYBOARD_UMS9117": "y"}, checks
        )
        with pytest.raises(DeviceTreeError, match="CONFIG_KEYBOARD_UMS9117=y"):
            verify_dtb_kconfig(tree, {"CONFIG_USB_MUSB_UMS9117": "y"}, checks)


def _binary_profile_layout_tree(
    *,
    memory_base: int = 0x80000000,
    memory_size: int = 0x03E00000,
    reserved_range: tuple[int, int] = (0x83F00000, 0x00100000),
    reserved_no_map: bool = True,
) -> bytes:
    """Construct boot-memory properties with an independent display DMA pool."""
    reserved_properties = [("reg", struct.pack(">II", *reserved_range))]
    if reserved_no_map:
        reserved_properties.append(("no-map", b""))
    return binary_tree(
        [],
        [
            (
                "chosen",
                [
                    (
                        "bootargs",
                        (
                            b"root=PARTUUID=46504c58-02 rootfstype=ext4 "
                            b"rootwait=10 rw init=/sbin/init\0"
                        ),
                    ),
                ],
                [],
            ),
            (
                f"memory@{memory_base:x}",
                [
                    ("device_type", b"memory\0"),
                    ("reg", struct.pack(">II", memory_base, memory_size)),
                ],
                [],
            ),
            (
                "reserved-memory",
                [
                    ("#address-cells", struct.pack(">I", 1)),
                    ("#size-cells", struct.pack(">I", 1)),
                    ("ranges", b""),
                ],
                [
                    (
                        "framebuffer@83f00000",
                        reserved_properties,
                        [],
                    ),
                    (
                        "codec-dma-pool",
                        [
                            ("compatible", b"shared-dma-pool\0"),
                            ("reusable", b""),
                            ("size", struct.pack(">I", 0x00400000)),
                            ("phandle", struct.pack(">I", 1)),
                        ],
                        [],
                    ),
                ],
            ),
            (
                "soc",
                [],
                [
                    (
                        "display@20800000",
                        [
                            ("reg", struct.pack(">II", 0x20800000, 0x1000)),
                            ("reg-names", b"lcdc\0"),
                            ("memory-region", struct.pack(">I", 1)),
                        ],
                        [],
                    )
                ],
            ),
        ],
    )


class DeviceTreePropertyTests:
    """Read properties from exact paths in binary FDT fixtures."""

    @staticmethod
    def test_exact_paths_do_not_mix_properties_from_different_nodes() -> None:
        """The same property name at root and child retains path ownership."""
        tree = binary_tree(
            [("compatible", b"vendor,board\0")],
            [
                (
                    "chosen",
                    [("compatible", b"fplinux,session\0"), ("bootargs", b"x\0")],
                    [],
                )
            ],
        )

        properties = exact_path_properties(tree, ("/", "/chosen"))

        assert (properties["/"]["compatible"]) == (b"vendor,board\0")
        assert (properties["/chosen"]["compatible"]) == (b"fplinux,session\0")
        assert (properties["/chosen"]["bootargs"]) == (b"x\0")

    @staticmethod
    def test_missing_exact_path_is_rejected() -> None:
        """A similarly named property cannot substitute for the requested node."""
        tree = binary_tree([("model", b"Demo\0")])

        with pytest.raises(DeviceTreeError, match=r"lacks node /chosen"):
            exact_path_properties(tree, "/chosen")

    @staticmethod
    def test_nul_string_parsers_reject_ambiguous_encodings() -> None:
        """Missing terminators and empty string-list members are not accepted."""
        with pytest.raises(DeviceTreeError, match="one NUL-terminated string"):
            parse_nul_string(b"Demo\0extra\0", "model")
        with pytest.raises(DeviceTreeError, match="NUL-terminated string-list"):
            parse_nul_string_list(b"vendor,board", "compatible")
        with pytest.raises(DeviceTreeError, match="empty string-list element"):
            parse_nul_string_list(b"vendor,board\0\0", "compatible")


class TargetIdentityTests:
    """Verify target identity against observable root properties in a DTB."""

    target = "demo-target"
    model = "Demo Phone (D-1)"
    compatibles = ("vendor,demo-phone", "vendor,demo-soc")

    @staticmethod
    def tree(
        *,
        model: bytes | None = b"Demo Phone (D-1)\0",
        compatible: bytes | None = b"vendor,demo-phone\0vendor,demo-soc\0",
    ) -> bytes:
        """Build a root identity while allowing individual properties to be omitted."""
        properties: list[tuple[str, bytes]] = []
        if model is not None:
            properties.append(("model", model))
        if compatible is not None:
            properties.append(("compatible", compatible))
        return binary_tree(properties)

    def test_matching_identity_is_accepted_from_a_binary_fdt_path(self, tmp_path: Path) -> None:
        """The verifier reads and accepts matching binary FDT properties."""
        path = tmp_path / "target.dtb"
        path.write_bytes(self.tree())

        verify_target_identity(path, self.target, self.model, self.compatibles)

    def test_model_mismatch_reports_the_target_and_both_values(self) -> None:
        """A different device model fails even when compatibles still match."""
        with pytest.raises(
            DeviceTreeError,
            match=r"demo-target DTB model mismatch: expected 'Demo Phone \(D-1\)', got 'Other'",
        ):
            verify_target_identity(
                self.tree(model=b"Other\0"),
                self.target,
                self.model,
                self.compatibles,
            )

    def test_compatible_order_is_part_of_the_identity(self) -> None:
        """SoC-first fallback ordering cannot pass a target-first contract."""
        with pytest.raises(DeviceTreeError, match="compatible mismatch"):
            verify_target_identity(
                self.tree(compatible=b"vendor,demo-soc\0vendor,demo-phone\0"),
                self.target,
                self.model,
                self.compatibles,
            )

    @pytest.mark.parametrize("missing", ["model", "compatible"])
    def test_required_identity_properties_cannot_be_omitted(self, missing: str) -> None:
        """Neither model nor compatible may be inferred from another artifact."""
        tree = self.tree(model=None) if missing == "model" else self.tree(compatible=None)
        with pytest.raises(DeviceTreeError, match=rf"root lacks property {missing}"):
            verify_target_identity(tree, self.target, self.model, self.compatibles)


class RootBootargsTests:
    """Verify external-root behavior from binary FDT properties."""

    root: ClassVar[dict[str, object]] = {
        "kind": "external",
        "filesystem": "ext4",
        "partuuid": "46504c58-02",
        "wait_seconds": 10,
    }

    @staticmethod
    def tree(bootargs: str) -> bytes:
        """Build one binary /chosen node with the requested command line."""
        return binary_tree([], [("chosen", [("bootargs", bootargs.encode() + b"\0")], [])])

    def test_exact_external_root_contract_is_accepted(self) -> None:
        """Allow unrelated diagnostics around the exact persistent-root options."""
        verify_root_bootargs(
            self.tree(
                "console=tty0 root=PARTUUID=46504c58-02 rootfstype=ext4 "
                "rootwait=10 rw init=/sbin/init panic=-1"
            ),
            self.root,
        )

    @pytest.mark.parametrize(
        "bootargs",
        [
            "root=PARTUUID=46504c59-02 rootfstype=ext4 rootwait=10 rw init=/sbin/init",
            (
                "root=PARTUUID=46504c58-02 rootfstype=ext4 rootwait=10 rw "
                "init=/sbin/init root=/dev/mmcblk0p2"
            ),
            "root=PARTUUID=46504c58-02 rootfstype=ext4 rootwait rw init=/sbin/init",
            "root=PARTUUID=46504c58-02 rootfstype=ext4 rootwait=10 ro init=/sbin/init",
            (
                "root=PARTUUID=46504c58-02 rootfstype=ext4 rootwait=10 rw "
                "init=/sbin/init rdinit=/init"
            ),
            "root=PARTUUID=46504c58-02 rootfstype=ext4 rootwait=10 rw init=/init",
        ],
        ids=[
            "wrong-partuuid",
            "second-root",
            "unbounded-wait",
            "read-only",
            "rdinit",
            "wrong-init",
        ],
    )
    def test_conflicting_or_unbounded_root_options_are_rejected(self, bootargs: str) -> None:
        """Reject command lines that can mount a different or unbounded root."""
        with pytest.raises(DeviceTreeError):
            verify_root_bootargs(self.tree(bootargs), self.root)


class ProfileLayoutDtbTests:
    """Verify fixed microSD boot-memory ownership from binary FDT properties."""

    layout: ClassVar[dict[str, int]] = {
        "ram_base": 0x80000000,
        "ram_size": 0x04000000,
        "fdt_load": 0x83E00000,
        "fdt_size": 0x00010000,
        "fdt_pad": 0x00003000,
        "framebuffer": 0x83F00000,
        "framebuffer_size": 0x00100000,
    }
    linux_memory: ClassVar[dict[str, int]] = {"base": 0x80000000, "size": 0x03E00000}

    def test_boot_layout_accepts_a_display_with_separate_dma_memory(self) -> None:
        """Native display buffers do not change the boot or external-root contract."""
        tree = _binary_profile_layout_tree()
        verify_profile_dtb_layout(tree, self.layout, self.linux_memory)
        verify_root_bootargs(
            tree,
            {
                "kind": "external",
                "filesystem": "ext4",
                "partuuid": "46504c58-02",
                "wait_seconds": 10,
            },
        )

    def test_linux_can_start_after_a_coprocessor_reservation(self) -> None:
        """A board's exact Linux range can exclude the first two MiB of physical RAM."""
        tree = _binary_profile_layout_tree(memory_base=0x80200000, memory_size=0x03C00000)
        verify_profile_dtb_layout(tree, self.layout, {"base": 0x80200000, "size": 0x03C00000})
        with pytest.raises(DeviceTreeError, match="lacks node /memory@80000000"):
            verify_profile_dtb_layout(tree, self.layout, self.linux_memory)

    def test_linux_cannot_claim_the_fixed_fdt_arena(self) -> None:
        """Even a matching target declaration cannot overlap the loaded DTB."""
        tree = _binary_profile_layout_tree(memory_size=0x03F00000)
        with pytest.raises(DeviceTreeError, match="overlaps"):
            verify_profile_dtb_layout(tree, self.layout, {"base": 0x80000000, "size": 0x03F00000})

    @pytest.mark.parametrize(
        ("mismatch", "message"),
        [
            ("memory", "memory range"),
            ("reserved", "framebuffer reservation"),
            ("mapped", "must be no-map"),
            ("padded", "padding exceeds"),
        ],
        ids=["memory-range", "framebuffer-size", "mapped-framebuffer", "fdt-padding"],
    )
    def test_memory_reservation_and_padded_fdt_mismatches_are_rejected(
        self, mismatch: str, message: str
    ) -> None:
        """Reject changed RAM ownership or an oversized DTB before the U-Boot handoff."""
        layout = dict(self.layout)
        if mismatch == "memory":
            tree = _binary_profile_layout_tree(memory_size=0x03DFF000)
        elif mismatch == "reserved":
            tree = _binary_profile_layout_tree(reserved_range=(0x83F00000, 0x000FF000))
        elif mismatch == "mapped":
            tree = _binary_profile_layout_tree(reserved_no_map=False)
        else:
            tree = _binary_profile_layout_tree()
            layout["fdt_size"] = len(tree) + 0x3000 - 1
        with pytest.raises(DeviceTreeError, match=message):
            verify_profile_dtb_layout(tree, layout, self.linux_memory)
