# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- the build loads this recipe from the target source directory.
"""Build the Xiaomi Qin 1s+ download stages for the SC9820E chain."""

from __future__ import annotations

import json
import shutil
import textwrap
from pathlib import Path
from typing import TYPE_CHECKING, Any

from fplinux_cli.build import inputs as inputs_build
from fplinux_cli.build import process as process_build
from fplinux_cli.build import sources as sources_build

if TYPE_CHECKING:
    from platforms.sc9820e.build.loader import LoaderBuildInputs

_LLVM = "/usr/lib/llvm23/bin/"


def _build_fdl1(source: Path, build: Path, *, sml_entry: int, jobs: int) -> None:
    compiler = (
        f"{_LLVM}clang --target=aarch64-none-elf -std=gnu89 "
        "-Wno-int-conversion -Wno-error=return-mismatch "
        f"-DCONFIG_QIN_RAM_SML_ENTRY=0x{sml_entry:x}"
    )
    make = [
        "make",
        f"O={build}",
        f"CC={compiler}",
        f"CPP={compiler} -E",
        "LD=ld.lld",
        f"AR={_LLVM}llvm-ar",
        f"NM={_LLVM}llvm-nm",
        f"OBJCOPY={_LLVM}llvm-objcopy",
        f"OBJDUMP={_LLVM}llvm-objdump",
        f"STRIP={_LLVM}llvm-strip",
        "PLATFORM_RELFLAGS=-fno-common -mstrict-align",
        "PLATFORM_LIBGCC=",
    ]
    process_build.run([*make, "sp9820e_1h10_config"], cwd=source)
    process_build.run([*make, "-B", f"-j{jobs}", "fdl1"], cwd=source)


def _build_fdl2(source: Path, build: Path, *, entry: int, jobs: int, card: bool = False) -> None:
    card_flag = " -DCONFIG_FPLINUX_CARD_BOOT" if card else ""
    make = [
        "make",
        "-C",
        str(source),
        f"O={build}",
        "ARCH=arm",
        "CROSS_COMPILE=arm-none-eabi-",
        "DTC=dtc",
        (
            f"KCFLAGS=-std=gnu89 -fmacro-prefix-map={source}=. "
            f"-DCONFIG_QIN_RAM_ENTRY=0x{entry:x}{card_flag}"
        ),
        "HOSTCFLAGS=-O2 -std=gnu89",
    ]
    process_build.run([*make, "sp9820e_1h10_defconfig"])
    process_build.run(
        [
            *make,
            "DEVICE_TREE=sp9820e_1h10",
            f"-j{jobs}",
            "u-boot.bin",
            "u-boot.dtb",
            "u-boot-dtb.bin",
        ]
    )


def _install_card_boot(
    source: Path, target: str, config: dict[str, Any], card_sources: tuple[Path, ...]
) -> None:
    """Build the platform card reader and the shared slot selector in FDL2."""
    directory = source / "arch/arm/lib"
    for member in card_sources:
        shutil.copyfile(inputs_build.require_file(member), directory / member.name)
    layout = config["layout"]
    values = {
        "FIT_ADDR": layout["fit_load"],
        "FIT_BYTES": layout["fit_size"],
        "DMA_ADDR": layout["dma_load"],
        "SESSION_ADDR": layout["session_load"],
        "FDT_ADDR": layout["fdt_load"],
        "FDT_BYTES": layout["fdt_size"],
        "RAMDISK_ADDR": layout["initramfs_load"],
        "RAMDISK_BYTES": layout["initramfs_size"],
        "KERNEL_STAGE": layout["kernel_stage"],
        "KERNEL_BYTES": layout["kernel_size"],
        "KERNEL_LOAD": layout["kernel_load"],
        "ENTRY_ADDR": config["bootstrap"]["layout"]["entry_load"],
    }
    lines = (
        "#ifndef FPLINUX_SC9820E_CARD_H",
        "#define FPLINUX_SC9820E_CARD_H",
        f"#define FPLINUX_CARD_TARGET {json.dumps(target)}",
        *(f"#define FPLINUX_CARD_{key} 0x{value:08x}U" for key, value in values.items()),
        "void sc9820e_card_boot(void);",
        "#endif",
        "",
    )
    (directory / "fplinux-sc9820e-card.h").write_text("\n".join(lines), encoding="ascii")
    with (directory / "Makefile").open("a", encoding="ascii") as stream:
        stream.write("\nobj-y += sc9820e-card.o sc9820e-sd.o\n")
    with (source / "lib/Makefile").open("a", encoding="ascii") as stream:
        stream.write(
            "\nobj-y += sha256.o\nCFLAGS_sha256.o += -Dsha256_csum_wd=fplinux_card_sha256_sum\n"
        )


def _build_sml(source: Path, build: Path, loader: dict[str, Any], *, jobs: int) -> None:
    check = source / "fplinux-placement.c"
    placement_check = textwrap.dedent("""\
        #include <platform_def.h>
        #if BL31_BASE != {sml_load:#x}
        #error "secure monitor base differs from target placement"
        #endif
        #if QIN_NS_ENTRY != {fdl2_entry:#x}
        #error "non-secure entry differs from target placement"
        #endif
        """)
    check.write_text(
        placement_check.format(sml_load=loader["sml_load"], fdl2_entry=loader["fdl2_load"] + 512),
        encoding="ascii",
    )
    process_build.run(
        [
            f"{_LLVM}clang",
            "--target=aarch64-none-elf",
            "-E",
            "-D__ASSEMBLER__",
            "-I",
            "include",
            "-I",
            "include/arch/aarch64",
            "-I",
            "plat/qin1splus/include",
            str(check),
            "-o",
            str(source / "fplinux-placement.i"),
        ],
        cwd=source,
    )
    compiler = f"{_LLVM}clang --target=aarch64-none-elf"
    process_build.run(
        [
            "make",
            f"-j{jobs}",
            f"BUILD_BASE={build}",
            "PLAT=qin1splus",
            "ARCH=aarch64",
            "DEBUG=0",
            f"CC={compiler}",
            f"AS={compiler}",
            f"CPP={compiler}",
            f"AR={_LLVM}llvm-ar",
            "LD=ld.lld",
            f"OC={_LLVM}llvm-objcopy",
            f"OD={_LLVM}llvm-objdump",
            "bl31",
        ],
        cwd=source,
    )


def build_stage(
    role: str,
    source: Path,
    build: Path,
    inputs: LoaderBuildInputs,
    *,
    jobs: int,
) -> tuple[Path, Path, Path]:
    """Apply the board patch and return the linked ELF, binary and map."""
    target_source = Path(__file__).parent
    patches = {"fdl1": "chipram.patch", "fdl2": "u-boot.patch", "sml": "trusted-firmware.patch"}
    sources_build.apply_patches(source, [inputs_build.require_file(target_source / patches[role])])
    target_config = inputs.boot.target_config
    loader = target_config["loader"]
    if role == "fdl1":
        _build_fdl1(source, build, sml_entry=loader["sml_load"], jobs=jobs)
        return (
            build / "nand_fdl/fdl1.axf",
            build / "nand_fdl/fdl1.bin",
            build / "nand_fdl/fdl1.map",
        )
    if role == "fdl2":
        if inputs.card_sources:
            _install_card_boot(source, inputs.boot.target, target_config, inputs.card_sources)
        _build_fdl2(
            source,
            build,
            entry=target_config["bootstrap"]["layout"]["entry_load"],
            jobs=jobs,
            card=bool(inputs.card_sources),
        )
        return build / "u-boot", build / "u-boot-dtb.bin", build / "u-boot.map"
    shutil.copytree(
        inputs_build.require_directory(target_source / "bl31"), source / "plat/qin1splus"
    )
    _build_sml(source, build, loader, jobs=jobs)
    base = build / "qin1splus/release"
    return base / "bl31/bl31.elf", base / "bl31.bin", base / "bl31/bl31.map"
