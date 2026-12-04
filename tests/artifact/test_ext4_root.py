# SPDX-License-Identifier: GPL-2.0-only
"""Actual-artifact tests for profile-owned ext4 root filesystem images."""

from __future__ import annotations

import os
import shutil
import struct
import subprocess
from dataclasses import dataclass, replace
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.alpine import rootfs_files
from fplinux_cli.alpine.rootfs_state import write_receipt
from fplinux_cli.artifacts.release_identity import ReleaseContext
from fplinux_cli.build.storage import card
from fplinux_cli.build.storage import ext4 as ext4_root
from fplinux_cli.common import sha256_file
from fplinux_cli.manifests.targets import load_target

from tests.artifact.test_system_card import _factory_media

if TYPE_CHECKING:
    from pathlib import Path


@dataclass(frozen=True)
class Ext4Inputs:
    """Normalized root bytes, filesystem policy and one image output directory."""

    root: Path
    source: Path
    os_release: Path
    output: Path
    spec: dict[str, Any]

    def plan(self, rootfs_recipe: str = "a" * 64) -> ext4_root.Ext4Plan:
        """Create one valid declared identity for the unchanged root tree."""
        return ext4_root.create_plan(
            self.spec,
            rootfs_recipe,
            {"recipe": rootfs_recipe, "sha256": "b" * 64},
            "c" * 64,
        )

    def build(self, plan: ext4_root.Ext4Plan | None = None) -> Path:
        """Publish the current fixture tree as its profile-owned image."""
        if plan is None:
            plan = self.plan()
        return ext4_root.build(self.source, self.output, plan)

    def dump_os_release(self, image: Path, *, member: str = "/etc/os-release") -> bytes:
        """Read one known file through ext4, independent of the producer receipt."""
        dumped = self.root / "dumped-os-release"
        result = subprocess.run(
            ["debugfs", "-R", f"dump {member} {dumped}", str(image)],
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )
        assert (result.returncode) == (0), result.stderr or result.stdout
        return dumped.read_bytes()


@pytest.fixture
def ext4_inputs(tmp_path: Path) -> Ext4Inputs:
    """Create one small normalized root tree and ext4 profile."""
    required = ("mke2fs", "e2fsck", "debugfs", "dumpe2fs")
    missing = [name for name in required if shutil.which(name) is None]
    if missing:
        pytest.fail("quality image lacks required ext4 tools: " + ", ".join(missing))
    root = tmp_path
    source = root / "normalized-root"
    (source / "etc").mkdir(parents=True)
    os_release = source / "etc/os-release"
    os_release.write_text('NAME="FPLinux"\nID=fplinux\nVERSION_ID="test"\n', encoding="utf-8")
    (source / "etc/issue").write_text("FPLinux test root\n", encoding="utf-8")
    output = root / "output"
    spec: dict[str, Any] = {
        "kind": "ext4-root",
        "filename": "FPLROOT.ext4",
        "partuuid": "46504c58-02",
        "label": "FPLROOT",
        "uuid": "042681b5-d000-5b78-9c16-8e8b2944594e",
        "size": 16 * 1024 * 1024,
        "block_size": 4096,
        "inode_size": 256,
    }
    return Ext4Inputs(root, source, os_release, output, spec)


class Ext4RootTests:
    """Build and inspect ext4 images through the real filesystem tools."""

    def test_builds_a_valid_ext4_artifact(self, ext4_inputs: Ext4Inputs) -> None:
        """The producer publishes the requested ext4 filesystem and root content."""
        plan = ext4_inputs.plan()
        image = ext4_inputs.build(plan)

        assert (image) == (ext4_inputs.output / "FPLROOT.ext4")
        assert (image.stat().st_size) == (ext4_inputs.spec["size"])
        with image.open("rb") as stream:
            stream.seek(1024 + 56)
            assert (struct.unpack("<H", stream.read(2))[0]) == (0xEF53)
        checked = subprocess.run(
            ["e2fsck", "-f", "-n", str(image)],
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )
        assert (checked.returncode) == (0), checked.stderr or checked.stdout
        assert (ext4_inputs.dump_os_release(image)) == (ext4_inputs.os_release.read_bytes())
        assert ext4_root.cache_hit(ext4_inputs.output, plan)

    def test_qin_factory_card_contains_the_composed_root_in_slot_a(
        self, ext4_inputs: Ext4Inputs, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        """The selected card root keeps its release identity inside the slotted ext4 image."""
        target = "xiaomi-qin-1s-plus"
        profile = load_target(target, "microsd-uboot")
        release = ReleaseContext("abcdef134578", "1.0.0", None, "abcdef134578" + "0" * 52)
        rootfs_files._stamp_release(  # noqa: SLF001 -- compose bytes before the ext4 writer.
            ext4_inputs.source, release, card_profile=profile["profile"]
        )
        base_world = ext4_inputs.source / "etc/fplinux/base-world"
        base_world.parent.mkdir()
        base_world.write_bytes(b"fplinux-session\n")
        rootfs = ext4_inputs.root / "rootfs.cpio"
        rootfs_files._write_rootfs_cpio(ext4_inputs.source, rootfs)  # noqa: SLF001
        recipe = "a" * 64
        write_receipt(rootfs.parent, recipe)
        monkeypatch.setenv("FPLINUX_ENVIRONMENT_ARTIFACT_RECIPE", "b" * 64)
        fit, manifest = _factory_media(ext4_inputs.root / "factory-media", b"qin kernel")

        image = card.build_partition(
            target,
            profile["image"],
            rootfs,
            recipe,
            ext4_inputs.output,
            fit=fit,
            personal_manifest=manifest,
            firmware={},
            feature_mask=0,
        )

        assert ext4_inputs.dump_os_release(image, member="/system/a/root/etc/os-release") == (
            b'NAME="FPLinux"\nID=fplinux\nVERSION_ID=1.0.0\nBUILD_ID=abcdef134578\n'
            b"FPLINUX_SYSTEM_CARD_PROFILE=microsd-uboot\n"
        )

    def test_uboot_card_can_grow_without_relocating_group_descriptors(
        self, ext4_inputs: Ext4Inputs
    ) -> None:
        """The initial ext4 artifact can keep the same descriptor layout up to the DOS limit."""
        profile = load_target("inoi-240-modern-4g", "microsd-uboot")
        image = replace(ext4_inputs, spec=profile["image"]).build()

        superblock = subprocess.run(
            ["dumpe2fs", "-h", str(image)],
            capture_output=True,
            text=True,
            check=True,
            timeout=30,
        ).stdout
        values = dict(line.split(":", 1) for line in superblock.splitlines() if ":" in line)
        assert "resize_inode" in values["Filesystem features"].split()
        # Each 4096-byte descriptor block describes 64 groups of 128 MiB.
        assert int(values["Reserved GDT blocks"]) >= 255

    def test_changed_rootfs_identity_misses_then_replaces_the_receipt(
        self, ext4_inputs: Ext4Inputs
    ) -> None:
        """One named rootfs identity change invalidates this ext4 cache entry."""
        first = ext4_inputs.plan()
        ext4_inputs.build(first)
        before = sha256_file(ext4_inputs.output / ext4_root.RECEIPT_NAME)

        changed = ext4_inputs.plan("d" * 64)

        assert not (ext4_root.cache_hit(ext4_inputs.output, changed))
        ext4_inputs.build(changed)
        assert ext4_root.cache_hit(ext4_inputs.output, changed)
        assert (before) != (sha256_file(ext4_inputs.output / ext4_root.RECEIPT_NAME))
        assert (
            ext4_inputs.dump_os_release(ext4_inputs.output / ext4_inputs.spec["filename"])
        ) == (ext4_inputs.os_release.read_bytes())

    def test_missing_and_tampered_images_are_rebuilt(self, ext4_inputs: Ext4Inputs) -> None:
        """Absent or modified published bytes cannot remain reusable."""
        plan = ext4_inputs.plan()
        image = ext4_inputs.build(plan)
        image.unlink()
        assert not (ext4_root.cache_hit(ext4_inputs.output, plan))

        image = ext4_inputs.build(plan)
        image.write_bytes(b"tampered\n")
        assert not (ext4_root.cache_hit(ext4_inputs.output, plan))

        rebuilt = ext4_inputs.build(plan)
        assert ext4_root.cache_hit(ext4_inputs.output, plan)
        assert (ext4_inputs.dump_os_release(rebuilt)) == (ext4_inputs.os_release.read_bytes())

    def test_rejected_root_tree_preserves_previous_complete_artifact(
        self, ext4_inputs: Ext4Inputs
    ) -> None:
        """A validation failure before publication leaves the prior image reusable."""
        plan = ext4_inputs.plan()
        image = ext4_inputs.build(plan)
        prior_image = image.read_bytes()
        prior_receipt = (ext4_inputs.output / ext4_root.RECEIPT_NAME).read_bytes()
        try:
            os.setxattr(ext4_inputs.os_release, "user.fplinux-test", b"unsupported")
        except OSError as error:
            pytest.skip(f"filesystem cannot create a test xattr: {error}")

        with pytest.raises(ext4_root.Ext4RootError, match="xattrs"):
            ext4_inputs.build(plan)

        assert (image.read_bytes()) == (prior_image)
        assert ((ext4_inputs.output / ext4_root.RECEIPT_NAME).read_bytes()) == (prior_receipt)
        assert ext4_root.cache_hit(ext4_inputs.output, plan)
