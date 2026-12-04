# SPDX-License-Identifier: GPL-2.0-only
"""Observe the card's running root and keep confirmation gated by the GUI."""

from __future__ import annotations

import hashlib
import shutil
from types import SimpleNamespace
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.runtime.connection import read_running_build

from tests import ROOT
from tests.host_process.rootfs.test_ramroot_init import install_shell
from tests.process import run_process

if TYPE_CHECKING:
    import subprocess
    from pathlib import Path

_BUILD = "0123456789ab"
_CARD = "run/fplinux-card/system"
_BOOT = "/usr/libexec/fplinux/card-boot"


def _write(root: Path, path: str, data: bytes) -> None:
    destination = root / path
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(data)


@pytest.fixture
def card_root(tmp_path: Path) -> Path:
    """Use a real shell and slot writer with kernel state represented by files."""
    root = tmp_path / "root"
    install_shell(root)
    (root / "tmp").mkdir()
    for applet in ("busybox", "rm", "sed", "uname"):
        (root / "bin" / applet).symlink_to("../libexec/busybox")
    _write(root, "sys/firmware/devicetree/base/chosen/fplinux,slot", b"b\x00")
    _write(root, "etc/os-release", f"BUILD_ID={_BUILD}\n".encode())
    _write(
        root,
        "proc/self/mountinfo",
        b"39 1 179:10 /system/b/root / rw - ext4 /dev/mmcblk1p2 rw\n"
        b"40 39 0:26 / /run rw - tmpfs tmpfs rw\n"
        b"41 40 179:10 / /run/fplinux-card rw - ext4 /dev/mmcblk1p2 rw\n",
    )
    _write(root, f"{_CARD}/target", b"nokia-ta1618\n")
    _write(root, f"{_CARD}/b/root/etc/os-release", (root / "etc/os-release").read_bytes())
    fit = b"verified test payload"
    _write(root, f"{_CARD}/b/FPLINUX.ITB", fit)
    header = f"FPLBOOT1 0000000002 00000021 {hashlib.sha256(fit).hexdigest()}\n".encode()
    record = header + hashlib.sha256(header).hexdigest().encode() + b"\n"
    _write(root, "dev/zero", bytes(512))
    _write(root, "dev/mmcblk1", b"")
    with (root / "dev/mmcblk1").open("r+b") as disk:
        disk.seek(2 * 1024**2)
        disk.write(record.ljust(512, b"\0"))
        disk.seek(16 * 1024**2)
        disk.write(fit.ljust(512, b"\0"))
    libexec = root / "usr/libexec/fplinux"
    libexec.mkdir(parents=True)
    shutil.copyfile(
        ROOT / "alpine/aports/fplinux-microsd-root/fplinux-card-boot", libexec / "card-boot"
    )
    (libexec / "card-boot").chmod(0o755)
    shutil.copyfile(ROOT / "scripts/fplinux_cli/runtime/card-slots.sh", libexec / "card-slots.sh")
    return root


def _run(root: Path, command: str) -> subprocess.CompletedProcess[str]:
    return run_process(
        ["busybox", "chroot", str(root), "/bin/sh", "-c", command],
        name="observe the actual system-card boot helper",
        timeout=10,
        env={"PATH": "/bin"},
    )


def test_pc_inspection_does_not_confirm_the_card(card_root: Path) -> None:
    def execute(
        _session: dict[str, object], command: str, **_options: object
    ) -> subprocess.CompletedProcess[str]:
        return _run(card_root, command)

    observed = read_running_build((SimpleNamespace(run_remote=execute), {}), inspect_card=True)
    assert observed.card_slot == "b"
    assert observed.build_id == _BUILD
    assert not (card_root / _CARD / "b/ready").exists()


def test_boot_confirms_only_after_the_graphical_session_is_ready(card_root: Path) -> None:
    before = _run(card_root, f"{_BOOT} confirm")
    assert before.returncode == 1
    assert "graphical phone session" in before.stderr
    _write(card_root, "run/fplinux-gui/ready", b"ready\n")
    ready = _run(card_root, f"{_BOOT} confirm")
    assert ready.returncode == 0, ready.stderr
    marker = card_root / _CARD / "b/ready"
    assert marker.read_text().split()[0] == _BUILD


def test_boot_rejects_backing_from_a_different_device(card_root: Path) -> None:
    mountinfo = card_root / "proc/self/mountinfo"
    mountinfo.write_bytes(mountinfo.read_bytes().replace(b"41 40 179:10", b"41 40 179:18"))
    result = _run(card_root, f"{_BOOT} inspect")
    assert result.returncode == 1
    assert "mounted root does not match" in result.stderr


def _trial_card(root: Path) -> None:
    trial = root / "run/fplinux-card-trial"
    trial.mkdir()
    (trial / "directories").write_text(
        "home/fplinux 700\netc/fplinux/card-access 700\n"
        "var/lib/fplinux 755\nvar/lib/bluetooth 700\n",
        encoding="ascii",
    )
    for directory in (
        "run/fplinux-card/data/home/fplinux",
        "run/fplinux-card/data/etc/fplinux/card-access",
        "run/fplinux-card/data/var/lib/fplinux/root-ssh",
        "run/fplinux-card/data/var/lib/bluetooth",
        "home/fplinux",
        "etc/fplinux/card-access",
        "var/lib/fplinux/root-ssh",
        "var/lib/bluetooth",
        "root/.ssh",
    ):
        (root / directory).mkdir(parents=True, exist_ok=True)
    (root / "bin/busybox").unlink()
    shutil.copyfile(
        ROOT / "tests/host_process/rootfs/fixtures/card-trial-busybox.sh", root / "bin/busybox"
    )
    (root / "bin/busybox").chmod(0o755)
    accounts = root / "usr/libexec/fplinux/accounts"
    shutil.copyfile(ROOT / "tests/host_process/rootfs/fixtures/card-trial-accounts.sh", accounts)
    accounts.chmod(0o755)
    _write(root, "run/fplinux-gui/ready", b"ready\n")
    with (root / "proc/self/mountinfo").open("ab") as mountinfo:
        mountinfo.write(b"42 41 179:10 /data /run/fplinux-card/data ro - ext4 /dev/mmcblk1p2 rw\n")


def test_trial_enables_persistent_mounts_only_after_confirmation(card_root: Path) -> None:
    _trial_card(card_root)
    result = _run(card_root, f"{_BOOT} confirm")

    assert result.returncode == 0, result.stderr
    calls = (card_root / "run/trial-calls").read_text().splitlines()
    assert calls[:2] == ["sync -f /run/fplinux-card/system"] * 2
    assert calls[2:] == [
        "umount -l /run/fplinux-card/data",
        "mount --bind /run/fplinux-card/data/home/fplinux /home/fplinux",
        "mount --bind /run/fplinux-card/data/etc/fplinux/card-access /etc/fplinux/card-access",
        "mount --bind /run/fplinux-card/data/var/lib/fplinux /var/lib/fplinux",
        "mount --bind /run/fplinux-card/data/var/lib/bluetooth /var/lib/bluetooth",
        "mount --bind /run/fplinux-card/data/var/lib/fplinux/root-ssh /root/.ssh",
        "accounts",
        "blockdev --setrw /dev/mmcblk1p1",
        "blockdev --getro /dev/mmcblk1p1",
    ]
    assert (card_root / _CARD / "b/ready").is_file()
    assert (card_root / "run/fplinux-card-trial/released").is_file()


@pytest.mark.parametrize(
    "mount",
    [
        b"42 41 179:10 /other /run/fplinux-card/data ro - ext4 /dev/mmcblk1p2 rw\n",
        b"42 41 179:10 /data /run/fplinux-card/data ro - ext4 /dev/mmcblk2p2 rw\n",
        b"42 41 179:18 /data /run/fplinux-card/data ro - ext4 /dev/mmcblk1p2 rw\n",
        b"42 41 179:10 /data /run/fplinux-card/data ro - tmpfs /dev/mmcblk1p2 rw\n",
        (
            b"42 41 179:10 /data /run/fplinux-card/data ro - ext4 /dev/mmcblk1p2 rw\n"
            b"43 42 179:10 /data /run/fplinux-card/data ro - ext4 /dev/mmcblk1p2 rw\n"
        ),
    ],
    ids=("wrong-root", "wrong-partition", "wrong-device", "wrong-filesystem", "stacked"),
)
def test_trial_refuses_unexpected_data_mount(card_root: Path, mount: bytes) -> None:
    _trial_card(card_root)
    mountinfo = card_root / "proc/self/mountinfo"
    original = mountinfo.read_bytes().splitlines(keepends=True)
    mountinfo.write_bytes(b"".join(original[:-1]) + mount)

    result = _run(card_root, f"{_BOOT} confirm")

    assert result.returncode != 0
    assert "trial system data mount" in result.stderr
    assert (card_root / _CARD / "b/ready").is_file()
    assert (card_root / "run/trial-calls").read_text().splitlines() == [
        "sync -f /run/fplinux-card/system",
        "sync -f /run/fplinux-card/system",
    ]
    assert not (card_root / "run/fplinux-card-trial/released").exists()


def test_trial_without_data_mount_can_complete_release(card_root: Path) -> None:
    _trial_card(card_root)
    mountinfo = card_root / "proc/self/mountinfo"
    mountinfo.write_bytes(b"".join(mountinfo.read_bytes().splitlines(keepends=True)[:-1]))

    result = _run(card_root, f"{_BOOT} confirm")

    assert result.returncode == 0, result.stderr
    calls = (card_root / "run/trial-calls").read_text().splitlines()
    assert not any(call.startswith("umount ") for call in calls)
    assert (card_root / "run/fplinux-card-trial/released").is_file()


def test_trial_without_gui_ready_keeps_trial_mounts_closed(card_root: Path) -> None:
    _trial_card(card_root)
    (card_root / "run/fplinux-gui/ready").unlink()

    result = _run(card_root, f"{_BOOT} confirm")

    assert result.returncode != 0
    assert "graphical phone session" in result.stderr
    assert not (card_root / "run/trial-calls").exists()
    assert not (card_root / _CARD / "b/ready").exists()


def test_failed_confirmation_sync_keeps_trial_mounts_closed(card_root: Path) -> None:
    _trial_card(card_root)
    (card_root / "run/fail-confirm-sync").touch()
    result = _run(card_root, f"{_BOOT} confirm")

    assert result.returncode != 0
    assert "Cannot flush the system card" in result.stderr
    assert (card_root / "run/trial-calls").read_text().splitlines() == [
        "sync -f /run/fplinux-card/system",
        "sync -f /run/fplinux-card/system",
    ]
    assert not (card_root / "run/fplinux-card-trial/released").exists()


def test_trial_accounts_failure_does_not_mark_release_complete(card_root: Path) -> None:
    _trial_card(card_root)
    (card_root / "run/fail-card-accounts").touch()

    result = _run(card_root, f"{_BOOT} confirm")

    assert result.returncode != 0
    assert "Cannot connect the confirmed system accounts" in result.stderr
    assert (card_root / _CARD / "b/ready").is_file()
    calls = (card_root / "run/trial-calls").read_text().splitlines()
    assert calls[-1] == "accounts"
    assert not (card_root / "run/fplinux-card-trial/released").exists()
