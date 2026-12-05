# SPDX-License-Identifier: GPL-2.0-only
"""Read the startup pair and persistent data from the generated ext4 partition."""

from __future__ import annotations

import hashlib
import tarfile
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.alpine import rootfs_files
from fplinux_cli.alpine.rootfs_state import ROOTFS_NAME, write_receipt
from fplinux_cli.artifacts.release_identity import ReleaseContext
from fplinux_cli.build.storage.card import build_partition, write_apk_state
from fplinux_cli.common import sha256_file
from fplinux_cli.device_data.cpio import create_device_data_initramfs
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.runtime.card_media import prepare_manual_card_media

from tests.fdt import binary_tree
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path

_TARGET = "nokia-ta1618"
_OTHER_TARGET = "inoi-240-modern-4g"
_RECIPE = "a" * 64
_OS_RELEASE = (
    b"NAME=FPLinux\nVERSION_ID=1.0.0\nBUILD_ID=abcdef134578\n"
    b"FPLINUX_SYSTEM_CARD_PROFILE=microsd-uboot\n"
)
_NOTE = b"persistent note with exact bytes\n"
_BASE_WORLD = b"fplinux-session\nfplinux-settings\n"
_WORLD = _BASE_WORLD + b"fplinux-clocks\n"


@pytest.fixture
def packaged_root(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    """Build a real cpio with both release files and shared state."""
    source = tmp_path / "source"
    for directory in (
        "etc/apk/keys",
        "etc/fplinux",
        "home/fplinux",
        "lib/apk/db",
        "lib/apk/keys",
        "lib/firmware/ums9117",
    ):
        (source / directory).mkdir(parents=True, exist_ok=True)
    (source / "etc/os-release").write_bytes(b"NAME=FPLinux\n")
    profile = load_target(_TARGET, "microsd-uboot")
    release = ReleaseContext("abcdef134578", "1.0.0", None, "abcdef134578" + "0" * 52)
    rootfs_files._stamp_release(  # noqa: SLF001 -- compose bytes before the ext4 writer.
        source, release, card_profile=profile["profile"]
    )
    (source / "etc/apk/arch").write_bytes(b"armv7\n")
    (source / "etc/apk/world").write_bytes(_WORLD)
    (source / "etc/fplinux/base-world").write_bytes(_BASE_WORLD)
    (source / "etc/apk/keys/system.rsa.pub").write_bytes(b"distribution key bytes\n")
    (source / "etc/apk/keys/backup.txt").write_bytes(b"unrelated backup bytes\n")
    (source / "lib/apk/db/installed").write_bytes(b"P:fplinux-session\nV:1.0.0-r0\n\n")
    (source / "lib/apk/keys/local.rsa.pub").write_bytes(b"local public key bytes\n")
    (source / "lib/apk/keys/local.rsa.pub").chmod(0o640)
    (source / "etc/fplinux/brightness.conf").write_bytes(b"levels=1,2,3\n")
    (source / "home/fplinux/note.txt").write_bytes(_NOTE)
    (source / "lib/firmware/ums9117/device.bin").write_bytes(b"device firmware\n")
    archive = tmp_path / ROOTFS_NAME
    _pack_root(source, archive)
    write_receipt(tmp_path, _RECIPE)
    monkeypatch.setenv("FPLINUX_ENVIRONMENT_ARTIFACT_RECIPE", "b" * 64)
    return archive


def _pack_root(source: Path, archive: Path) -> None:
    run_process(
        [
            "sh",
            "-c",
            'find . -print0 | cpio --null -o -H newc >"$1"',
            "root-archive",
            str(archive),
        ],
        cwd=source,
        name="pack a root for the real ext4 writer",
        timeout=5,
        check=True,
    )


def test_card_apk_state_copies_solver_files_and_public_keys(
    packaged_root: Path, tmp_path: Path
) -> None:
    archive = tmp_path / "apk-state.tar"
    write_apk_state(packaged_root, archive)

    expected = {
        "etc/apk/arch": (0o644, b"armv7\n"),
        "etc/apk/keys/system.rsa.pub": (0o644, b"distribution key bytes\n"),
        "etc/apk/world": (0o644, _WORLD),
        "lib/apk/db/installed": (0o644, b"P:fplinux-session\nV:1.0.0-r0\n\n"),
        "lib/apk/keys/local.rsa.pub": (0o640, b"local public key bytes\n"),
    }
    assert archive.stat().st_mode & 0o777 == 0o644
    with tarfile.open(archive) as payload:
        assert payload.getnames() == list(expected)
        for member in payload:
            assert member.isfile()
            assert (member.uid, member.gid) == (0, 0)
            mode, contents = expected[member.name]
            assert member.mode == mode
            source = payload.extractfile(member)
            assert source is not None
            with source:
                assert source.read() == contents

    repeated = tmp_path / "repeated.tar"
    write_apk_state(packaged_root, repeated)
    assert repeated.read_bytes() == archive.read_bytes()


def _debugfs(image: Path, command: str) -> str:
    return run_process(
        ["debugfs", "-R", command, str(image)],
        name="inspect the actual ext4 partition",
        timeout=5,
        check=True,
    ).stdout


def _debugfs_bytes(image: Path, path: str, output: Path) -> bytes:
    _debugfs(image, f"dump {path} {output}")
    return output.read_bytes()


def _factory_media(work: Path, kernel: bytes) -> tuple[Path, Path]:
    work.mkdir()
    dtb = binary_tree(
        [],
        [
            (
                "fplinux-session",
                [("fplinux,features", bytes(4)), ("fplinux,boot-purpose", bytes(4))],
                [],
            )
        ],
    )
    ramdisk = b"bootstrap" + create_device_data_initramfs({}).ljust(4096, b"\0")
    fit = binary_tree(
        [],
        [
            (
                "images",
                [],
                [
                    ("kernel", [("data", kernel)], []),
                    (
                        "fdt",
                        [("data", dtb)],
                        [
                            (
                                "hash",
                                [("algo", b"sha256\0"), ("value", hashlib.sha256(dtb).digest())],
                                [],
                            )
                        ],
                    ),
                    (
                        "ramdisk",
                        [("data", ramdisk)],
                        [
                            (
                                "hash",
                                [
                                    ("algo", b"sha256\0"),
                                    ("value", hashlib.sha256(ramdisk).digest()),
                                ],
                                [],
                            )
                        ],
                    ),
                ],
            )
        ],
    )
    template = work / "template.itb"
    template.write_bytes(fit)
    return prepare_manual_card_media(template, work, {}, feature_mask=0)


def test_factory_pair_and_shared_tree_are_on_ext4(packaged_root: Path, tmp_path: Path) -> None:
    spec = load_target(_TARGET, "microsd-uboot")["image"]
    output = tmp_path / "factory"
    fit, manifest = _factory_media(tmp_path / "first-fit", b"first kernel")
    first_fit = fit.read_bytes()
    image = build_partition(
        _TARGET,
        spec,
        packaged_root,
        _RECIPE,
        output,
        fit=fit,
        personal_manifest=manifest,
        firmware={},
        feature_mask=0,
    )
    assert image.stat().st_size == 64 * 1024 * 1024
    assert not _debugfs(image, "stat /system/active")
    assert _debugfs(image, "cat /system/target") == _TARGET + "\n"
    assert _debugfs_bytes(image, "/system/a/FPLINUX.ITB", tmp_path / "first-dump") == first_fit
    assert _debugfs(image, "cat /system/a/personal.manifest").encode() == manifest.read_bytes()
    assert _debugfs(image, "cat /system/a/root/etc/os-release").encode() == _OS_RELEASE
    assert _debugfs(image, "cat /system/a/base-world").encode() == _BASE_WORLD
    assert _debugfs(image, "cat /system/a/root/etc/apk/world").encode() == _WORLD
    assert _debugfs(image, "cat /system/a/root/etc/fplinux/brightness.conf") == "levels=1,2,3\n"
    assert not _debugfs(image, "cat /system/a/root/home/fplinux/note.txt")
    assert _debugfs(image, "cat /data/home/fplinux/note.txt").encode() == _NOTE
    assert "Mode:  0700" in _debugfs(image, "stat /data/home/fplinux")
    assert "Mode:  0700" in _debugfs(image, "stat /data/var/lib/fplinux/root-ssh")
    assert (
        _debugfs(image, "cat /system/a/root/lib/firmware/ums9117/device.bin")
        == "device firmware\n"
    )
    assert not _debugfs(image, "stat /data/lib/firmware/ums9117/device.bin")
    assert not _debugfs(image, "stat /system/b")
    assert not _debugfs(image, "stat /system/a/ready")
    inode = image.stat().st_ino
    assert (
        build_partition(
            _TARGET,
            spec,
            packaged_root,
            _RECIPE,
            output,
            fit=fit,
            personal_manifest=manifest,
            firmware={},
            feature_mask=0,
        )
        .stat()
        .st_ino
        == inode
    )
    before = sha256_file(image)
    fit, manifest = _factory_media(tmp_path / "second-fit", b"second kernel")
    new_fit = fit.read_bytes()
    build_partition(
        _TARGET,
        spec,
        packaged_root,
        _RECIPE,
        output,
        fit=fit,
        personal_manifest=manifest,
        firmware={},
        feature_mask=0,
    )
    assert sha256_file(image) != before
    assert _debugfs_bytes(image, "/system/a/FPLINUX.ITB", tmp_path / "second-dump") == new_fit


def test_install_partition_awaits_personalization_and_reuses_the_shared_root(
    packaged_root: Path, tmp_path: Path
) -> None:
    spec = load_target(_TARGET, "microsd-uboot")["image"]
    output = tmp_path / "install"
    image = build_partition(_TARGET, spec, packaged_root, _RECIPE, output, fit=None)
    assert _debugfs(image, "cat /system/a/root/etc/os-release").encode() == _OS_RELEASE
    for path in (
        "/system/active",
        "/system/target",
        "/system/a/FPLINUX.ITB",
        "/system/a/ready",
        "/system/a/base-world",
    ):
        assert not _debugfs(image, f"stat {path}")
    assert "Mode:  0700" in _debugfs(image, "stat /data/etc/fplinux/card-access")
    inode = image.stat().st_ino
    reused = build_partition(_OTHER_TARGET, spec, packaged_root, _RECIPE, output, fit=None)
    assert reused.stat().st_ino == inode


def test_clean_install_partition_home_is_owned_by_the_application_account(
    packaged_root: Path, tmp_path: Path
) -> None:
    source = tmp_path / "source"
    (source / "home/fplinux/note.txt").unlink()
    _pack_root(source, packaged_root)
    write_receipt(tmp_path, _RECIPE)

    spec = load_target(_TARGET, "microsd-uboot")["image"]
    image = build_partition(_TARGET, spec, packaged_root, _RECIPE, tmp_path / "install", fit=None)

    home = _debugfs(image, "stat /data/home/fplinux")
    assert "Mode:  0700" in home
    assert "User:   100" in home
    assert "Group:   102" in home
    assert "User:     0" in _debugfs(image, "stat /data/etc/fplinux/card-access")
