# SPDX-License-Identifier: GPL-2.0-only
"""Linked host checks of supplemental initramfs transfer and Linux DT properties."""

from __future__ import annotations

import hashlib
import random
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.build.device_tree import exact_path_properties
from fplinux_cli.device_data.cpio import create_device_data_initramfs
from fplinux_cli.device_data.inputs import FirmwareInput

from tests import ROOT
from tests.c_harness import compile_c
from tests.fdt import binary_tree
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture(scope="module")
def device_data_peer(tmp_path_factory: pytest.TempPathFactory) -> Path:
    """Link the production transfer with host libc and a guarded memory arena."""
    work = tmp_path_factory.mktemp("device-data-peer")
    includes = work / "include"
    includes.mkdir()
    (includes / "ums9117-common").symlink_to(ROOT / "platforms/ums9117/common")
    executable = work / "device-data"
    bootstrap = ROOT / "platforms/ums9117/bootstrap/src"
    compile_c(
        executable,
        [
            "-std=c99",
            "-pedantic",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-ffunction-sections",
            f"-I{bootstrap}",
            f"-I{ROOT / 'platforms/shared/bootstrap'}",
            f"-I{ROOT / 'include/fplinux'}",
            f"-I{includes}",
            str(ROOT / "tests/host_tool/ums9117/bootstrap/device-data.c"),
            str(bootstrap / "boot-session.c"),
            "-Wl,--gc-sections",
        ],
        name="compile device-data transfer host peer",
        check=True,
    )
    return executable


ARENA_BYTES = 0x10000


def _firmware(contents: bytes) -> FirmwareInput:
    return FirmwareInput(
        source="profile.bin",
        destination="fplinux/profile.bin",
        contents=contents,
        sha256=hashlib.sha256(contents).hexdigest(),
    )


def _tree() -> bytes:
    return binary_tree(
        [],
        [
            (
                "chosen",
                [
                    ("bootargs", b"init=/init\0"),
                    ("linux,initrd-start", b"\xe5" * 4),
                    ("linux,initrd-end", b"\xf6" * 4),
                ],
                [],
            )
        ],
    )


def _transfer(peer: Path, directory: Path, capsule: bytes | None) -> tuple[str, bytes, bytes]:
    (directory / "tree.dtb").write_bytes(_tree())
    if capsule is not None:
        (directory / "device-data.cpio").write_bytes(capsule)
    result = run_process(
        [str(peer)],
        name="run device-data transfer host peer",
        cwd=directory,
        timeout=10,
        check=True,
    )
    return (
        result.stdout.strip(),
        (directory / "result.dtb").read_bytes(),
        (directory / "arena.bin").read_bytes(),
    )


def test_missing_capsule_clears_initrd_properties_and_preserves_memory(
    tmp_path: Path, device_data_peer: Path
) -> None:
    status, tree, arena = _transfer(device_data_peer, tmp_path, None)

    assert status == "0 0"
    assert arena == b"n" * ARENA_BYTES
    assert exact_path_properties(tree, "/chosen")["/chosen"] == {
        "bootargs": b"init=/init\0",
        "linux,initrd-start": b"\0" * 4,
        "linux,initrd-end": b"\0" * 4,
    }


@pytest.mark.parametrize(
    "scenario", ["valid", "reader", "wrong-node", "missing", "nonzero", "short"]
)
def test_feature_personalization_requires_exact_session_zero_u32_properties(
    tmp_path: Path, device_data_peer: Path, scenario: str
) -> None:
    value = b"\0" * (3 if scenario == "short" else 4)
    if scenario == "nonzero":
        value = b"\0\0\0\1"
    properties = (
        []
        if scenario == "missing"
        else [
            ("fplinux,features", value),
            ("fplinux,boot-purpose", b"\0" * 4),
        ]
    )
    node = "chosen" if scenario == "wrong-node" else "fplinux-session"
    tree = binary_tree([], [(node, properties, [])])
    (tmp_path / "tree.dtb").write_bytes(tree)
    result = run_process(
        [str(device_data_peer), "reader" if scenario == "reader" else "mode"],
        name="personalize session features in a host DTB",
        cwd=tmp_path,
        timeout=10,
        check=True,
    )
    actual = (tmp_path / "result.dtb").read_bytes()
    if scenario in ("valid", "reader"):
        assert result.stdout.strip() == "1"
        session = exact_path_properties(actual, "/fplinux-session")["/fplinux-session"]
        assert session["fplinux,features"] == (b"\0" * 4 if scenario == "reader" else b"\0\0\0\5")
        assert session["fplinux,boot-purpose"] == (
            b"\0\0\0\1" if scenario == "reader" else b"\0" * 4
        )
    else:
        assert result.stdout.strip() == "0"
        assert actual == tree


def test_capsule_is_copied_below_dtb_and_published_as_linux_initrd(
    tmp_path: Path, device_data_peer: Path
) -> None:
    groups = {"audio-profile": (_firmware(b"audio profile\0"),)}
    capsule = create_device_data_initramfs(groups)

    status, tree, arena = _transfer(device_data_peer, tmp_path, capsule)

    assert status == f"0 {len(capsule)}"
    assert arena == b"n" * (ARENA_BYTES - len(capsule)) + capsule
    properties = exact_path_properties(tree, "/chosen")["/chosen"]
    assert properties["bootargs"] == b"init=/init\0"
    assert properties["linux,initrd-start"] == (0x83E00000 - len(capsule)).to_bytes(4, "big")
    assert properties["linux,initrd-end"] == b"\x83\xe0\x00\x00"


def test_capsule_that_exceeds_arena_leaves_tree_and_memory_untouched(
    tmp_path: Path, device_data_peer: Path
) -> None:
    contents = random.Random(1).randbytes(2 * ARENA_BYTES)  # noqa: S311 -- fixed non-secret test input.
    capsule = create_device_data_initramfs({"audio-profile": (_firmware(contents),)})
    assert len(capsule) > ARENA_BYTES

    status, tree, arena = _transfer(device_data_peer, tmp_path, capsule)

    assert status == "1 0"
    assert tree == _tree()
    assert arena == b"n" * ARENA_BYTES
