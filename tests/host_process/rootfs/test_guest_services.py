# SPDX-License-Identifier: GPL-2.0-only
"""Exercise feature-dependent service activation in an isolated guest root."""

from __future__ import annotations

import configparser
import shlex
import shutil
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.host_process.rootfs.test_ramroot_init import install_shell
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path

APORTS = ROOT / "alpine/aports"
SERVICES = (
    ("fplinux-audiod", "fplinux-audiod", 1),
    ("fplinux-bluetooth", "fplinux-bluetooth-setup", 2),
    ("fplinux-bluez", "bluetooth", 2),
    ("fplinux-bluealsa", "bluealsa", 3),
    ("fplinux-bluetooth", "fplinux-obexd", 2),
    ("fplinux-wifi", "fplinux-wifi", 8),
)


def install_guest_features(root: Path, features: bytes | None, purpose: bytes | None) -> None:
    install_shell(root)
    # The isolated root has no devfs; shell redirections still need a sink.
    (root / "dev").mkdir()
    (root / "dev/null").touch()
    for applet in ("od", "tr"):
        (root / "bin" / applet).symlink_to("../libexec/busybox")
    helper_dir = root / "usr/libexec/fplinux"
    helper_dir.mkdir(parents=True)
    for name in ("guest-feature", "guest-service.sh", "guest-activation"):
        shutil.copyfile(APORTS / "fplinux-base" / name, helper_dir / name)
    for name in ("guest-feature", "guest-activation"):
        (helper_dir / name).chmod(0o755)
    session_node = root / "proc/device-tree/fplinux-session"
    session_node.mkdir(parents=True)
    if features is not None:
        (session_node / "fplinux,features").write_bytes(features)
    if purpose is not None:
        (session_node / "fplinux,boot-purpose").write_bytes(purpose)


@pytest.mark.parametrize(("package", "service", "required"), SERVICES)
@pytest.mark.parametrize(
    ("features", "purpose"),
    [(0, 0), (1, 0), (2, 0), (8, 0), (10, 0), (15, 0), (15, 1)],
    ids=("empty", "audio", "bluetooth", "wifi", "wireless", "all", "reader"),
)
def test_services_start_only_with_required_features(  # noqa: PLR0913, PLR0917 -- pytest parameters.
    tmp_path: Path, package: str, service: str, required: int, features: int, purpose: int
) -> None:
    install_guest_features(tmp_path, features.to_bytes(4, "big"), purpose.to_bytes(4, "big"))
    skipped = purpose != 0 or features & required != required
    service_dir = tmp_path / "etc/init.d"
    service_dir.mkdir(parents=True)
    shutil.copyfile(APORTS / package / f"{service}.initd", service_dir / service)
    # The setup service invokes its firmware helper instead of OpenRC's default start.
    firmware = tmp_path / "bin/fplinux-bluetooth"
    firmware.write_text("#!/bin/sh\nprintf 'started\\n'\n", encoding="ascii")
    firmware.chmod(0o755)
    for command in ("checkpath", "dbus-send", "rm"):
        peer = tmp_path / "bin" / command
        peer.write_text("#!/bin/sh\nprintf '%s\\n' \"$0\" >>/effects\n", encoding="ascii")
        peer.chmod(0o755)
    lifecycle = (
        "if command -v start_pre >/dev/null; then start_pre || exit $?; fi; "
        "start || exit $?; "
        "if command -v start_post >/dev/null; then start_post || exit $?; fi; "
        "status || exit $?; "
        "if command -v stop_pre >/dev/null; then stop_pre || exit $?; fi; "
        "stop || exit $?; "
        "if command -v stop_post >/dev/null; then stop_post || exit $?; fi"
        if skipped
        else "start"
    )
    harness = (
        "einfo() { :; }; ebegin() { :; }; eend() { :; }; "
        "start() { printf 'started\\n'; }; "
        f"RC_SVCNAME={service}; . /etc/init.d/{service}; {lifecycle}"
    )
    result = run_process(
        ["/bin/busybox", "chroot", str(tmp_path), "/bin/sh", "-c", harness],
        name="start the service under the selected guest mode",
        timeout=5,
        env={"PATH": "/bin"},
    )
    assert result.returncode == 0, result.stderr
    assert result.stderr == ""
    assert result.stdout == ("" if skipped else "started\n")
    assert not (tmp_path / "effects").exists()


@pytest.mark.parametrize(
    ("descriptor", "daemon", "arguments"),
    [
        (
            "fplinux-bluez/org.bluez.service",
            "/usr/lib/bluetooth/bluetoothd",
            [],
        ),
        (
            "fplinux-bluez/org.bluez.obex.service",
            "/usr/lib/bluetooth/obexd",
            ["--system-bus", "--root=/", "--plugin=opp,filesystem,bluetooth", "--exit-on-idle"],
        ),
        (
            "fplinux-wpa-supplicant/fi.w1.wpa_supplicant1.service",
            "/sbin/wpa_supplicant",
            ["-u"],
        ),
    ],
)
@pytest.mark.parametrize(
    ("features", "purpose"), [(0, 0), (1, 0), (2, 0), (8, 0), (10, 0), (15, 1)]
)
def test_dbus_activation_requires_its_own_feature(  # noqa: PLR0913, PLR0917 -- pytest parameters.
    tmp_path: Path, descriptor: str, daemon: str, arguments: list[str], features: int, purpose: int
) -> None:
    install_guest_features(tmp_path, features.to_bytes(4, "big"), purpose.to_bytes(4, "big"))
    required = 8 if "supplicant" in descriptor else 2
    allowed = purpose == 0 and features & required == required
    executable = tmp_path / daemon.lstrip("/")
    executable.parent.mkdir(parents=True, exist_ok=True)
    executable.write_text(
        "#!/bin/sh\nfor argument do printf '%s\\n' \"$argument\"; done\n",
        encoding="ascii",
    )
    executable.chmod(0o755)
    entry = configparser.ConfigParser(interpolation=None)
    entry.read(APORTS / descriptor, encoding="utf-8")
    activation = shlex.split(entry["D-BUS Service"]["Exec"])
    result = run_process(
        ["/bin/busybox", "chroot", str(tmp_path), *activation],
        name="activate a wireless daemon through its D-Bus service command",
        timeout=5,
        env={"PATH": "/bin"},
    )
    assert result.returncode == (0 if allowed else 1), result.stderr
    assert result.stderr == ""
    assert result.stdout.splitlines() == (arguments if allowed else [])


@pytest.mark.parametrize(
    ("features", "purpose"),
    [
        (None, b"\0\0\0\0"),
        (b"", b"\0\0\0\0"),
        (b"\0\0\1", b"\0\0\0\0"),
        (b"\0\0\0\1\0", b"\0\0\0\0"),
        (b"\0\0\0\x10", b"\0\0\0\0"),
        (b"\0\0\0\x0f", None),
        (b"\0\0\0\x0f", b"\0\0\0\2"),
    ],
)
def test_invalid_handoff_never_enables_features(
    tmp_path: Path, features: bytes | None, purpose: bytes | None
) -> None:
    install_guest_features(tmp_path, features, purpose)
    result = run_process(
        ["/bin/busybox", "chroot", str(tmp_path), "/usr/libexec/fplinux/guest-feature", "audio"],
        name="read malformed guest handoff properties",
        timeout=5,
        env={"PATH": "/bin"},
    )
    assert result.returncode == 1
    assert result.stderr == ""
