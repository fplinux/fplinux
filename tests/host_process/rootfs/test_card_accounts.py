# SPDX-License-Identifier: GPL-2.0-only
"""Verify the numeric identities shared by card slots and package installation."""

from __future__ import annotations

import shutil
import stat
from pathlib import Path
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.host_process.rootfs.test_ramroot_init import install_shell
from tests.process import run_process

if TYPE_CHECKING:
    import subprocess


def install_accounts(root: Path, *, dbus: bool = False) -> None:
    install_shell(root)
    for applet in (
        "addgroup",
        "adduser",
        "awk",
        "cat",
        "chmod",
        "chown",
        "chpasswd",
        "grep",
        "id",
        "ln",
        "mktemp",
        "mv",
        "passwd",
        "readlink",
        "rm",
        "stat",
    ):
        (root / "bin" / applet).symlink_to("../libexec/busybox")
    devices = root / "etc" / "init.d"
    devices.mkdir(parents=True)
    account_files = devices.parent
    (account_files / "passwd").write_bytes(b"root:x:0:0:root:/root:/bin/sh\n")
    (account_files / "group").write_bytes(b"root:x:0:root\nusers:x:100:\n")
    (account_files / "shadow").write_bytes(b"root:!:20000:0:99999:7:::\n")
    (root / "dev").mkdir()
    (root / "dev" / "null").touch()
    libexec = root / "usr" / "libexec" / "fplinux"
    libexec.mkdir(parents=True)
    launcher = libexec.parent / "dbus-daemon-launch-helper"
    if dbus:
        daemon = root / "usr/bin/dbus-daemon"
        daemon.parent.mkdir()
        daemon.touch(mode=0o755)
        launcher.touch()
        launcher.chmod(0o4750)

    aports = ROOT / "alpine" / "aports"
    shutil.copyfile(aports / "fplinux-base" / "fplinux-accounts", libexec / "accounts")
    (libexec / "accounts").chmod(0o755)
    shutil.copyfile(aports / "fplinux-base" / "fplinux-devices.initd", devices / "fplinux-devices")
    shutil.copyfile(
        aports / "fplinux-session" / "fplinux-session.pre-install", root / "pre-install"
    )


def run_in_slot(root: Path, commands: str, *, name: str) -> subprocess.CompletedProcess[str]:
    return run_process(
        ["busybox", "chroot", str(root), "/bin/sh", "-ec", commands],
        name=name,
        timeout=5,
        env={"PATH": "/bin"},
    )


@pytest.mark.parametrize(
    ("setup", "dbus"),
    [
        pytest.param(". /etc/init.d/fplinux-devices; start", False, id="boot"),
        pytest.param(". /etc/init.d/fplinux-devices; start", True, id="boot-with-dbus"),
        pytest.param("/bin/sh /pre-install", False, id="apk-install"),
    ],
)
def test_account_creation_keeps_the_shared_home_identity(
    tmp_path: Path, setup: str, *, dbus: bool
) -> None:
    install_accounts(tmp_path, dbus=dbus)
    result = run_in_slot(
        tmp_path,
        f"{setup}; {setup}; id -u fplinux; id -g fplinux; id -G fplinux"
        + ("; id -u messagebus; id -g messagebus; id -gn messagebus" if dbus else ""),
        name="create application accounts in a fresh root and repeat the operation",
    )

    assert result.returncode == 0, result.stderr
    assert not (tmp_path / "etc/shadow").is_symlink()
    user_id, group_id, memberships, *messagebus = result.stdout.splitlines()
    assert user_id == "100"
    assert group_id == "102"
    assert set(memberships.split()) == {"101", "102"}
    if dbus:
        bus_user, bus_group, bus_name = messagebus
        assert int(bus_user) > 0
        assert int(bus_group) > 0
        assert bus_name == "messagebus"
        passwd = (tmp_path / "etc/passwd").read_text().splitlines()
        assert sum(line.startswith("messagebus:") for line in passwd) == 1
        permissions = (tmp_path / "usr/libexec/dbus-daemon-launch-helper").stat()
        assert permissions.st_uid == 0
        assert permissions.st_gid == int(bus_group)
        assert permissions.st_mode & 0o7777 == 0o4750


def test_card_password_changes_survive_slot_update_and_rollback(tmp_path: Path) -> None:
    first_slot = tmp_path / "a"
    next_slot = tmp_path / "b"
    for slot in (first_slot, next_slot):
        install_accounts(slot, dbus=slot == next_slot)
        (slot / "var/lib").mkdir(parents=True)
        mountinfo = slot / "proc/self/mountinfo"
        mountinfo.parent.mkdir(parents=True)
        mountinfo.write_text(
            "62 31 179:2 /data/var/lib/fplinux /var/lib/fplinux rw - ext4 /dev/mmcblk0p2 rw\n",
            encoding="ascii",
        )

    first_state = first_slot / "var/lib/fplinux"
    next_state = next_slot / "var/lib/fplinux"
    first_state.mkdir()
    boot = ". /etc/init.d/fplinux-devices; start"
    first = run_in_slot(
        first_slot,
        f"{boot}; printf '%s\\n' 'fplinux:initial-test-password' 'root:root-test-password'"
        " | chpasswd -c sha512; cat /etc/shadow",
        name="set both passwords in the first system-card slot",
    )
    assert first.returncode == 0, first.stderr
    assert (first_slot / "etc/shadow").readlink() == Path("/var/lib/fplinux/shadow")
    assert (first_state / "shadow").read_text() == first.stdout
    first_entries = dict(line.split(":", 1) for line in first.stdout.splitlines())
    assert first_entries["fplinux"].startswith("$6$")
    assert first_entries["root"].startswith("$6$")

    # Give the newly booted root the same state directory the card bootstrap bind-mounts.
    first_state.rename(next_state)
    next_result = run_in_slot(next_slot, f"{boot}; cat /etc/shadow", name="boot the new slot")
    assert next_result.returncode == 0, next_result.stderr
    assert (next_slot / "etc/shadow").readlink() == Path("/var/lib/fplinux/shadow")
    assert len(next_result.stdout.splitlines()) == 3
    next_entries = dict(line.split(":", 1) for line in next_result.stdout.splitlines())
    assert next_entries["fplinux"] == first_entries["fplinux"]
    assert next_entries["root"] == first_entries["root"]
    assert next_entries["messagebus"].startswith("!:")

    changed = run_in_slot(
        next_slot,
        "passwd -l fplinux; cat /etc/shadow",
        name="lock the account with the system passwd command",
    )
    assert changed.returncode == 0, changed.stderr
    assert f"fplinux:!{first_entries['fplinux']}" in changed.stdout
    assert (next_state / "shadow").read_text() == changed.stdout
    next_state.rename(first_state)

    rollback = run_in_slot(first_slot, f"{boot}; cat /etc/shadow", name="return to the first slot")
    assert rollback.returncode == 0, rollback.stderr
    assert rollback.stdout == changed.stdout
    shadow = (first_state / "shadow").stat()
    assert (shadow.st_uid, shadow.st_gid, stat.S_IMODE(shadow.st_mode)) == (0, 0, 0o600)
