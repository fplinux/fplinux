# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the card init mount decisions through simulated kernel operations."""

from __future__ import annotations

import shutil
from typing import TYPE_CHECKING

from tests import ROOT
from tests.host_process.rootfs.test_ramroot_init import install_shell
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_pending_card_installs_readonly_backing_and_temporary_overlays(tmp_path: Path) -> None:
    root = tmp_path / "init"
    root.mkdir()
    install_shell(root)
    for directory in (
        "dev",
        "proc",
        "sys/block/mmcblk0/device",
        "run",
        "newroot",
        "etc/fplinux-card",
    ):
        (root / directory).mkdir(parents=True, exist_ok=True)
    (root / "dev/kmsg").touch()
    for name in ("mmcblk0", "mmcblk0p1", "mmcblk0p2"):
        (root / "dev" / name).touch()
    (root / "sys/block/mmcblk0/device/type").write_text("SD\n")
    (root / "sys/block/mmcblk0/mmcblk0p2").mkdir()
    (root / "sys/block/mmcblk0/mmcblk0p2/start").write_text("4259840\n")
    identity = root / "etc/fplinux-card"
    for name, content in {
        "target": b"nokia-ta1618\n",
        "build-id": b"0123456789ab\n",
        "root-start": b"4259840\n",
        "root-uuid": b"fixture-uuid\n",
        "disk-id": b"XLPF",
        "wait-seconds": b"1\n",
    }.items():
        (identity / name).write_bytes(content)
    chosen = root / "sys/firmware/devicetree/base/chosen"
    chosen.mkdir(parents=True)
    (chosen / "fplinux,slot").write_bytes(b"a\0")
    directories = root / "etc/fplinux/card-data-directories"
    directories.parent.mkdir()
    directories.write_text("home/fplinux 700\nvar/lib/fplinux 755\n")
    backing = root / "run/fplinux-card"
    for path in ("system/a/root/etc", "system/a/root/sbin", "system/a/root/usr/libexec/fplinux"):
        (backing / path).mkdir(parents=True, exist_ok=True)
    (backing / "system/target").write_bytes(b"nokia-ta1618\n")
    (backing / "system/a/root/etc/os-release").write_bytes(b"BUILD_ID=0123456789ab\n")
    init = backing / "system/a/root/sbin/init"
    init.write_bytes(b"fixture\n")
    init.chmod(0o755)
    slots = backing / "system/a/root/usr/libexec/fplinux/card-slots.sh"
    slots.write_text("#!/bin/sh\nprintf 'pending\\n'\n")
    for path in ("home/fplinux", "var/lib/fplinux"):
        (backing / "data" / path).mkdir(parents=True)
        (backing / "system/a/root" / path).mkdir(parents=True)
        (root / "newroot" / path).mkdir(parents=True)
    (root / "newroot/var/lib/fplinux/root-ssh").mkdir()
    (root / "newroot/root/.ssh").mkdir(parents=True)
    shutil.copyfile(ROOT / "alpine/cardroot-init.sh", root / "init")
    shutil.copyfile(
        ROOT / "tests/host_process/rootfs/fixtures/card-init-busybox.sh", root / "bin/busybox"
    )
    (root / "bin/busybox").chmod(0o755)

    result = run_process(
        ["/bin/busybox", "chroot", str(root), "/bin/sh", "/init"],
        name="exercise pending card root mount ordering",
        timeout=5,
    )

    assert result.returncode == 0, result.stderr
    calls = (root / "run/card-init-calls").read_text().splitlines()
    protection = calls.index("blockdev --setro /dev/mmcblk0p1")
    writable_root = calls.index("mount -t ext4 -o remount,rw /dev/mmcblk0p2 /run/fplinux-card")
    readonly_backing = calls.index("mount -o remount,bind,ro /run/fplinux-card/data")
    overlays = [line for line in calls if line.startswith("mount -t overlay overlay ")]
    assert protection < writable_root < readonly_backing
    assert len(overlays) == 2
    assert all("lowerdir=/run/fplinux-card/data/" in line for line in overlays)
    assert not any(line.startswith("mount --bind /run/fplinux-card/data/") for line in calls)
    assert (root / "run/fplinux-card-trial/directories").read_text() == directories.read_text()
