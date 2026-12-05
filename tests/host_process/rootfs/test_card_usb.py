# SPDX-License-Identifier: GPL-2.0-only
"""Exercise phone USB and SSH scripts inside an isolated root filesystem."""

from __future__ import annotations

import shutil
import subprocess
import time
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path
    from subprocess import CompletedProcess

GADGET = ROOT / "alpine/aports/fplinux-usb-gadget"
SSH = ROOT / "alpine/aports/fplinux-ssh"
BOUNDARY = ROOT / "tests/host_process/rootfs/fixtures/card-usb-boundary.sh"
PUBLIC_KEY = b"AAAAC3NzaC1lZDI1NTE5AAAAIAABAgMEBQYHCAkKCwwNDg8QERITFBUWFxgZGhscHR4f"
NETWORK = (
    b"usb_serial=630dcd2966c4336691125448bbb25b4f\n"
    b"phone_address=172.19.45.6\n"
    b"host_address=172.19.45.5\n"
    b"netmask=255.255.255.252\n"
    b"broadcast=172.19.45.7\n"
    b"device_mac=02:00:00:00:00:01\n"
    b"host_mac=02:00:00:00:00:02\n"
)
SESSION_RECORD = (
    b"\x87\x78\x20"
    b"630dcd2966c4336691125448bbb25b4f"
    b"\x6b"
    b"172.19.45.6"
    b"\x6b"
    b"172.19.45.5"
    b"\x6f"
    b"255.255.255.252"
    b"\x6b"
    b"172.19.45.7"
    b"\x71"
    b"02:00:00:00:00:01"
    b"\x71"
    b"02:00:00:00:00:02"
)


@pytest.fixture(scope="module")
def session_record_tool(tmp_path_factory: pytest.TempPathFactory) -> Path:
    output = tmp_path_factory.mktemp("usb-session-record") / "usb-session-record"
    result = run_process(
        [
            "cc",
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            str(GADGET / "usb-session-record.c"),
            "-ltinycbor",
            "-o",
            str(output),
        ],
        name="compile USB session record",
        timeout=30,
    )
    assert result.returncode == 0, result.stderr
    return output


@pytest.mark.parametrize(
    "encoded_address",
    [b"\x78\x21" + b"1" * 33, b"\x6b172.19.45.\xff"],
    ids=["unterminated-33-byte-field", "invalid-utf8"],
)
def test_session_record_reader_rejects_invalid_address_encoding(
    session_record_tool: Path, tmp_path: Path, encoded_address: bytes
) -> None:
    record = tmp_path / "session.cbor"
    record.write_bytes(SESSION_RECORD.replace(b"\x6b172.19.45.6", encoded_address))
    result = run_process([str(session_record_tool), "read", str(record)], name="read", timeout=5)
    assert result.returncode == 1
    assert result.stdout == ""


@pytest.mark.parametrize(
    "field",
    [
        b"\x78\x20" + b"630dcd2966c4336691125448bbb25b4f",
        b"\x6b172.19.45.6",
        b"\x6b172.19.45.5",
        b"\x6f255.255.255.252",
        b"\x6b172.19.45.7",
        b"\x7102:00:00:00:00:01",
        b"\x7102:00:00:00:00:02",
    ],
    ids=["serial", "phone", "host", "netmask", "broadcast", "device-mac", "host-mac"],
)
def test_session_record_reader_rejects_wrong_type_in_each_field(
    session_record_tool: Path, tmp_path: Path, field: bytes
) -> None:
    record = tmp_path / "session.cbor"
    record.write_bytes(SESSION_RECORD.replace(field, b"\x01"))
    result = run_process([str(session_record_tool), "read", str(record)], name="read", timeout=5)
    assert result.returncode == 1
    assert result.stdout == ""


@pytest.mark.parametrize("address", ["1" * 33, "172.19.45.é"])
def test_session_record_writer_rejects_invalid_address_encoding(
    session_record_tool: Path, tmp_path: Path, address: str
) -> None:
    record = tmp_path / "session.cbor"
    result = run_process(
        [
            str(session_record_tool),
            "write",
            str(record),
            "630dcd2966c4336691125448bbb25b4f",
            address,
            "172.19.45.5",
            "255.255.255.252",
            "172.19.45.7",
            "02:00:00:00:00:01",
            "02:00:00:00:00:02",
        ],
        name="write",
        timeout=5,
    )
    assert result.returncode == 1
    assert not record.exists()


@pytest.fixture
def card_root(tmp_path: Path, session_record_tool: Path) -> Path:
    """Install the real entry points with replacements for the device and daemon boundaries."""
    for directory in (
        "bin",
        "dev",
        "lib",
        "libexec",
        "proc/device-tree/chosen",
        "proc/sys/net/ipv4",
        "run",
        "sbin",
        "sys/class/net/usb0",
        "sys/class/udc/controller",
        "sys/kernel/config/usb_gadget",
        "usr/bin",
        "usr/lib/ssh",
        "usr/libexec/fplinux",
        "usr/sbin",
    ):
        (tmp_path / directory).mkdir(parents=True)
    shutil.copy2("/bin/busybox", tmp_path / "libexec/busybox")
    shutil.copy2("/lib/ld-musl-x86_64.so.1", tmp_path / "lib/ld-musl-x86_64.so.1")
    shutil.copy2("/usr/lib/libtinycbor.so.0", tmp_path / "lib/libtinycbor.so.0")
    shutil.copy2(session_record_tool, tmp_path / "usr/libexec/fplinux/usb-session-record")
    for applet in (
        "awk",
        "cat",
        "chmod",
        "cmp",
        "dd",
        "grep",
        "mv",
        "od",
        "rm",
        "rmdir",
        "sed",
        "sha256sum",
        "sh",
        "stat",
        "tail",
        "tr",
        "uname",
        "wc",
    ):
        (tmp_path / "bin" / applet).symlink_to("/libexec/busybox")
    shutil.copy2(BOUNDARY, tmp_path / "libexec/boundary")
    for executable in (
        "bin/busybox",
        "bin/ln",
        "bin/mkdir",
        "sbin/ifconfig",
        "sbin/ip",
        "sbin/route",
        "usr/bin/dropbearkey",
        "usr/sbin/dropbear",
    ):
        (tmp_path / executable).symlink_to("/libexec/boundary")
    (tmp_path / "usr/lib/ssh/sftp-server").symlink_to("/bin/sh")
    for source, destination in (
        (GADGET / "fplinux-usb-gadget", "usr/libexec/fplinux/usb-gadget"),
        (GADGET / "fplinux-usb-network-policy.sh", "usr/libexec/fplinux/usb-network-policy.sh"),
        (GADGET / "fplinux-usb-transport.sh", "usr/libexec/fplinux/usb-transport.sh"),
        (SSH / "fplinux-ssh", "usr/libexec/fplinux/ssh-server"),
        (SSH / "fplinux-session-id", "usr/bin/fplinux-session-id"),
    ):
        shutil.copy2(source, tmp_path / destination)
    (tmp_path / "proc/device-tree/chosen/fplinux,boot-entry").write_bytes(b"sd\0")
    (tmp_path / "proc/sys/net/ipv4/ip_forward").write_bytes(b"0\n")
    # Device-status and shell redirections run against ordinary test files.
    (tmp_path / "dev/null").touch()
    return tmp_path


def provision_card(root: Path, transport: bytes = b"ncm") -> Path:
    access = root / "etc/fplinux/card-access"
    access.mkdir(mode=0o700, parents=True)
    for filename, contents in (
        ("device-id", bytes(range(32))),
        ("usb-network", (NETWORK + b"transport=" + transport + b"\n").ljust(256, b"\0")),
        ("client-key", PUBLIC_KEY),
        ("host-key", b"installed host key\n"),
    ):
        target = access / filename
        target.write_bytes(contents)
        target.chmod(0o600)
    return access


def run_entry(root: Path, program: str, *args: str) -> CompletedProcess[str]:
    return run_process(
        ["/bin/busybox", "chroot", str(root), program, *args],
        name=program,
        env={"PATH": "/bin", "LC_ALL": "C"},
        timeout=5,
    )


def test_dhcp_service_invokes_the_server_in_the_foreground(card_root: Path) -> None:
    """Source the shipped service in a root that also has its shared USB policy."""
    provision_card(card_root)
    service = card_root / "etc/init.d/fplinux-usb-dhcp"
    service.parent.mkdir()
    shutil.copyfile(GADGET / "fplinux-usb-dhcp.initd", service)
    busybox = card_root / "bin/busybox"
    busybox.unlink()
    shutil.copyfile(ROOT / "tests/host_process/rootfs/fixtures/busybox_dhcp.sh", busybox)
    busybox.chmod(0o755)
    (card_root / "run/fplinux-udhcpd.conf").write_text("interface usb0\n")

    result = run_entry(
        card_root,
        "/bin/sh",
        "-c",
        '. /etc/init.d/fplinux-usb-dhcp; exec "$command" $command_args',
    )
    assert result.returncode == 0, result.stderr
    assert result.stdout == "foreground DHCP started\n"


@pytest.mark.parametrize("boot", ["ram", "card"])
@pytest.mark.parametrize("transport", ["ncm", "rndis"])
def test_boot_configures_only_the_selected_usb_network(
    card_root: Path, boot: str, transport: str
) -> None:
    if boot == "card":
        provision_card(card_root, transport.encode("ascii"))
    else:
        (card_root / "proc/device-tree/chosen/fplinux,boot-entry").unlink()
        session = card_root / "proc/device-tree/fplinux-session"
        session.mkdir()
        (session / "fplinux,session-id").write_bytes(bytes(range(32)))
        (session / "fplinux,ssh-client-key").write_bytes(PUBLIC_KEY)
        network = NETWORK + f"transport={transport}\n".encode("ascii")
        (session / "fplinux,usb-session").write_bytes(network.ljust(256, b"\0"))

    result = run_entry(card_root, "/usr/libexec/fplinux/usb-gadget", "start")

    log = (card_root / "run/fplinux-usb-gadget.log").read_text()
    assert result.returncode == 0, log
    gadget = card_root / "sys/kernel/config/usb_gadget/fplinux"
    assert (gadget / "UDC").read_text() == "controller\n"
    assert (gadget / "idVendor").read_text() == "0x0525\n"
    assert (gadget / "idProduct").read_text() == "0xa4a6\n"
    assert (gadget / "strings/0x409/serialnumber").read_text() == (
        "630dcd2966c4336691125448bbb25b4f\n"
    )
    assert list((gadget / "functions").iterdir()) == [gadget / f"functions/{transport}.usb0"]
    config = gadget / "configs/c.1"
    assert [path.name for path in config.iterdir() if path.is_symlink()] == [f"{transport}.usb0"]
    assert (card_root / "run/ifconfig").read_text().splitlines() == [
        "usb0 172.19.45.6 netmask 255.255.255.252 broadcast 172.19.45.7 up",
        "usb0",
    ]
    dhcp = (card_root / "run/fplinux-udhcpd.conf").read_text().splitlines()
    assert dhcp[:3] == ["start 172.19.45.5", "end 172.19.45.5", "interface usb0"]
    assert "option router" not in "\n".join(dhcp)
    session = card_root / "run/fplinux-usb-session.cbor"
    assert session.read_bytes() == SESSION_RECORD
    assert session.stat().st_mode & 0o777 == 0o600
    assert not (card_root / "run/fplinux-usb-session.conf").exists()
    ssh = run_entry(card_root, "/usr/libexec/fplinux/ssh-server")
    assert ssh.returncode == 0, ssh.stderr
    assert "172.19.45.6:22" in (card_root / "run/dropbear").read_text().splitlines()


@pytest.mark.parametrize("boot", ["ram", "card"])
def test_boot_rejects_network_record_without_transport(card_root: Path, boot: str) -> None:
    if boot == "card":
        access = provision_card(card_root)
        (access / "usb-network").write_bytes(NETWORK.ljust(256, b"\0"))
    else:
        (card_root / "proc/device-tree/chosen/fplinux,boot-entry").unlink()
        session = card_root / "proc/device-tree/fplinux-session"
        session.mkdir()
        (session / "fplinux,session-id").write_bytes(bytes(range(32)))
        (session / "fplinux,usb-session").write_bytes(NETWORK.ljust(256, b"\0"))
    result = run_entry(card_root, "/usr/libexec/fplinux/usb-gadget", "start")
    assert result.returncode != 0
    assert not (card_root / "sys/kernel/config/usb_gadget/fplinux").exists()


def test_trial_card_ssh_starts_only_after_shared_mounts_are_released(card_root: Path) -> None:
    provision_card(card_root)
    (card_root / "run/fplinux-usb-session.cbor").write_bytes(SESSION_RECORD)
    trial = card_root / "run/fplinux-card-trial"
    trial.mkdir()
    process = subprocess.Popen(
        ["/bin/busybox", "chroot", str(card_root), "/usr/libexec/fplinux/ssh-server"],
        env={"PATH": "/bin", "LC_ALL": "C"},
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        deadline = time.monotonic() + 5
        while not (card_root / "run/fplinux-ssh/authorized_keys").exists():
            assert process.poll() is None
            assert time.monotonic() < deadline
            time.sleep(0.02)
        assert process.poll() is None
        assert not (card_root / "run/dropbear").exists()
        (trial / "released").touch()
        stdout, stderr = process.communicate(timeout=5)
        assert process.returncode == 0, stderr
        assert stdout == ""
        assert (card_root / "run/dropbear").exists()
    finally:
        if process.poll() is None:
            process.kill()
            process.communicate()


def test_installed_card_ssh_reuses_the_host_key_and_requires_the_installed_client_key(
    card_root: Path,
) -> None:
    access = provision_card(card_root)
    (card_root / "run/fplinux-usb-session.cbor").write_bytes(SESSION_RECORD)
    (card_root / "run/random-pending").touch()

    result = run_entry(card_root, "/usr/libexec/fplinux/ssh-server")

    assert result.returncode == 0, result.stderr
    assert (card_root / "run/dropbear").read_text().splitlines() == [
        "-F",
        "-E",
        "-r",
        "/etc/fplinux/card-access/host-key",
        "-D",
        "/run/fplinux-ssh",
        "-l",
        "usb0",
        "-p",
        "172.19.45.6:22",
        "-s",
        "-j",
        "-k",
        "-m",
    ]
    authorized = card_root / "run/fplinux-ssh/authorized_keys"
    assert authorized.stat().st_mode & 0o777 == 0o600
    assert authorized.read_bytes().splitlines()[0].split()[:3] == [
        b"no-port-forwarding,no-agent-forwarding,no-X11-forwarding",
        b"ssh-ed25519",
        PUBLIC_KEY,
    ]
    assert (access / "host-key").read_bytes() == b"installed host key\n"
    assert not (card_root / "run/fplinux-ssh/dropbear_ed25519_host_key").exists()


def test_pc_assisted_ssh_uses_transient_host_key_and_device_tree_client(card_root: Path) -> None:
    access = provision_card(card_root)
    (card_root / "proc/device-tree/chosen/fplinux,boot-entry").write_bytes(b"ram\0")
    session = card_root / "proc/device-tree/fplinux-session"
    session.mkdir()
    session_client_key = PUBLIC_KEY[:-1] + b"g"
    (session / "fplinux,session-id").write_bytes(b"a" * 32)
    (session / "fplinux,ssh-client-key").write_bytes(session_client_key)
    (card_root / "run/fplinux-usb-session.cbor").write_bytes(SESSION_RECORD)

    result = run_entry(card_root, "/usr/libexec/fplinux/ssh-server")

    assert result.returncode == 0, result.stderr
    host_key = "run/fplinux-ssh/dropbear_ed25519_host_key"
    assert (card_root / "run/dropbear").read_text().splitlines()[2:4] == ["-r", f"/{host_key}"]
    assert "-m" in (card_root / "run/dropbear").read_text().splitlines()
    assert (card_root / host_key).read_text() == "generated host key\n"
    assert (card_root / "run/fplinux-ssh/authorized_keys").read_bytes().split()[
        2
    ] == session_client_key
    assert (access / "host-key").read_bytes() == b"installed host key\n"


@pytest.mark.parametrize("record", [b"", b"\x44\xac\x13\x2d\x06", SESSION_RECORD + b"\0"])
def test_ssh_rejects_invalid_usb_session_record(card_root: Path, record: bytes) -> None:
    provision_card(card_root)
    (card_root / "run/fplinux-usb-session.cbor").write_bytes(record)

    result = run_entry(card_root, "/usr/libexec/fplinux/ssh-server")

    assert result.returncode != 0
    assert "invalid USB session configuration" in result.stderr
    assert not (card_root / "run/dropbear").exists()


@pytest.mark.parametrize("insecure_key", [False, True], ids=["not-installed", "insecure-host-key"])
def test_card_boot_without_private_provisioning_leaves_usb_access_disabled(
    card_root: Path, *, insecure_key: bool
) -> None:
    if insecure_key:
        (provision_card(card_root) / "host-key").chmod(0o644)

    result = run_entry(card_root, "/usr/libexec/fplinux/usb-gadget", "start")

    assert result.returncode == 0
    assert not (card_root / "sys/kernel/config/usb_gadget/fplinux").exists()
    assert not (card_root / "run/fplinux-udhcpd.conf").exists()


def test_network_record_from_another_card_cannot_publish_usb_access(card_root: Path) -> None:
    access = provision_card(card_root)
    (access / "device-id").write_bytes(b"x" * 32)

    result = run_entry(card_root, "/usr/libexec/fplinux/usb-gadget", "start")

    assert result.returncode != 0
    log = (card_root / "run/fplinux-usb-gadget.log").read_text()
    assert "FAIL stage=validate_usb_session" in log
    assert not (card_root / "run/fplinux-udhcpd.conf").exists()


def test_autonomous_identity_does_not_appear_as_an_ephemeral_session(card_root: Path) -> None:
    provision_card(card_root)
    session = card_root / "proc/device-tree/fplinux-session"
    session.mkdir()
    (session / "fplinux,session-id").write_bytes(b"a" * 32)

    autonomous = run_entry(card_root, "/usr/bin/fplinux-session-id")

    assert autonomous.returncode != 0
    assert autonomous.stdout == ""
    (card_root / "proc/device-tree/chosen/fplinux,boot-entry").write_bytes(b"ram\0")
    assisted = run_entry(card_root, "/usr/bin/fplinux-session-id")
    assert assisted.returncode == 0
    assert assisted.stdout == "61" * 32 + "\n"
