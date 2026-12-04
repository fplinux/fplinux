# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the reader's filesystem probe without a real card or mount."""

from __future__ import annotations

import shutil
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.host_process.rootfs.test_ramroot_init import install_shell
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path

_RUNTIME = ROOT / "scripts/fplinux_cli/runtime"
_BUSYBOX = ROOT / "tests/host_process/runtime/fixtures/card-inspect/busybox.sh"


@pytest.mark.parametrize(
    ("filesystem", "recovery", "failure"),
    [
        pytest.param("", False, False, id="blank"),
        pytest.param('TYPE="vfat"', False, False, id="other-filesystem"),
        pytest.param('TYPE="ext4"', True, False, id="dirty-ext4"),
        pytest.param('TYPE="ext4"', False, False, id="clean-ext4"),
        pytest.param('TYPE="ext4"', False, True, id="unmount-failed"),
    ],
)
def test_inspect_requires_ext4_and_never_writes_card_bytes(
    tmp_path: Path, filesystem: str, *, recovery: bool, failure: bool
) -> None:
    """KEEP: non-ext4 never reaches journal reads; only clean ext4 is mounted ro,noload."""
    root = tmp_path / "reader"
    root.mkdir()
    install_shell(root)
    shutil.copyfile(_BUSYBOX, root / "bin/busybox")
    (root / "bin/busybox").chmod(0o755)
    for directory in (
        "dev",
        "run",
        "proc/self",
        "proc/device-tree/fplinux-session",
        "sys/block/mmcblk0/device",
        "tmp/fplinux-card-update.TEST",
    ):
        (root / directory).mkdir(parents=True, exist_ok=True)
    (root / "proc/device-tree/fplinux-session/fplinux,boot-purpose").write_bytes(b"\0\0\0\1")
    (root / "proc/self/mountinfo").write_text("1 0 0:1 / / rw - overlay overlay rw\n")
    (root / "proc/swaps").write_text("Filename Type Size Used Priority\n")
    (root / "sys/block/mmcblk0/device/type").write_text("SD\n")
    (root / "dev/mmcblk0").write_bytes(b"disk data")
    partition = bytearray(2048)
    if recovery:
        partition[1120] = 4
    (root / "dev/mmcblk0p2").write_bytes(partition)
    before = (root / "dev/mmcblk0p2").read_bytes()
    (root / "run/blkid-result").write_text(f"/dev/mmcblk0p2: {filesystem}\n")
    if failure:
        (root / "run/umount-fail").touch()
    work = root / "tmp/fplinux-card-update.TEST"
    for name in ("card-inspect.sh", "card-slots.sh"):
        shutil.copyfile(_RUNTIME / name, work / name)

    result = run_process(
        [
            "/bin/busybox",
            "chroot",
            str(root),
            "/bin/sh",
            "/tmp/fplinux-card-update.TEST/card-inspect.sh",  # noqa: S108 -- isolated test root.
            "/dev/mmcblk0",
            "example-target",
        ],
        name="inspect a simulated card in the RAM reader",
        timeout=10,
    )

    calls_path = root / "run/inspect-calls"
    calls = calls_path.read_text().splitlines() if calls_path.exists() else []
    assert (root / "dev/mmcblk0p2").read_bytes() == before
    assert result.returncode == (1 if failure else 0)
    if filesystem != 'TYPE="ext4"':
        assert "ext4 partition: unavailable" in result.stdout
        assert "ext4 journal: recovery flag not set" not in result.stdout
        assert calls == []
    elif recovery:
        assert "ext4 journal: recovery needed" in result.stdout
        assert calls == ["journal-read"]
    else:
        assert "ext4 journal: recovery flag not set" in result.stdout
        assert calls[0] == "journal-read"
        assert calls[1].startswith("mount -t ext4 -o ro,noload,nosuid,nodev,noexec ")
        assert calls[2].startswith("umount ")
        if failure:
            assert "Cannot unmount the inspected card" in result.stderr
