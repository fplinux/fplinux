# SPDX-License-Identifier: GPL-2.0-only
"""Wi-Fi DHCP lease events with a controlled ip command."""

from __future__ import annotations

import os
import shutil
from dataclasses import dataclass
from typing import TYPE_CHECKING

import cbor2
import pytest

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path
    from subprocess import CompletedProcess

SESSION = ROOT / "alpine/aports/fplinux-session"


@dataclass(frozen=True)
class DhcpHook:
    """An isolated lease directory and address/route command trace."""

    directory: Path
    script: Path
    trace: Path
    environment: dict[str, str]

    def event(self, name: str, **options: str) -> None:
        """Deliver one udhcpc event with its exported lease options."""
        result = self.event_result(name, **options)
        assert result.returncode == 0, result.stderr

    def event_result(self, name: str, **options: str) -> CompletedProcess[str]:
        """Deliver an event and retain its exit status."""
        return run_process(
            ["/bin/sh", str(self.script), name],
            name=f"run Wi-Fi DHCP {name} event",
            timeout=5,
            env={**self.environment, **options},
        )

    def record(self, name: str) -> bytes:
        """Read the exact CBOR document published by the hook."""
        return (self.directory / f"{name}.cbor").read_bytes()


@pytest.fixture(scope="module")
def dhcp_tools(tmp_path_factory: pytest.TempPathFactory) -> Path:
    tools = tmp_path_factory.mktemp("wifi-dhcp-tools")
    for tool, source in (
        ("wifi-dhcp-records", SESSION / "wifi-dhcp-records.c"),
        ("status-reader", ROOT / "tests/host_tool/gui/session/wifi-dhcp-status.c"),
    ):
        compile_c(
            tools / tool,
            [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{SESSION}",
                str(source),
                str(SESSION / "session-wifi-dhcp-records.c"),
                "-ltinycbor",
            ],
            name=f"compile Wi-Fi DHCP {tool}",
        )
    return tools


@pytest.fixture
def dhcp_hook(tmp_path: Path, dhcp_tools: Path) -> DhcpHook:
    directory = tmp_path / "lease"
    directory.mkdir()
    trace = tmp_path / "ip-trace"
    script = tmp_path / "wifi-udhcpc-hook"
    shutil.copyfile(SESSION / script.name, script)
    (tmp_path / "wifi-dhcp-records").symlink_to(dhcp_tools / "wifi-dhcp-records")
    for command in ("ip", "resolvconf"):
        peer = tmp_path / command
        shutil.copyfile(ROOT / f"tests/host_tool/gui/session/wifi-dhcp-{command}.sh", peer)
        peer.chmod(0o755)
    return DhcpHook(
        directory,
        script,
        trace,
        {
            "FPLINUX_WIFI_DHCP_STATE": str(directory),
            "IP_TRACE": str(trace),
            "LD_LIBRARY_PATH": os.environ.get("LD_LIBRARY_PATH", ""),
            "PATH": f"{tmp_path}:/usr/bin:/bin",
            "interface": "wlan-test",
        },
    )


def test_dhcp_renews_then_removes_only_wifi_lease(dhcp_hook: DhcpHook) -> None:
    dhcp_hook.event("bound", ip="192.0.2.70", mask="24", router="192.0.2.1")
    assert dhcp_hook.record("status") == cbor2.dumps(["192.0.2.70"])
    assert dhcp_hook.record("address") == cbor2.dumps("192.0.2.70/24")
    assert dhcp_hook.record("routes") == cbor2.dumps([["default", "192.0.2.1", 600]])

    dhcp_hook.event("renew", ip="192.0.2.70", mask="24", router="192.0.2.2")
    assert dhcp_hook.record("status") == cbor2.dumps(["192.0.2.70"])
    assert dhcp_hook.record("routes") == cbor2.dumps([["default", "192.0.2.2", 600]])

    dhcp_hook.event("deconfig")
    assert not list(dhcp_hook.directory.iterdir())
    assert dhcp_hook.trace.read_text().splitlines() == [
        "-4 addr add 192.0.2.70/24 broadcast + dev wlan-test",
        "-4 route add default via 192.0.2.1 dev wlan-test metric 600 protocol 16 onlink",
        "-4 route del default via 192.0.2.1 dev wlan-test metric 600 protocol 16",
        "-4 route add default via 192.0.2.2 dev wlan-test metric 600 protocol 16 onlink",
        "-4 route del default via 192.0.2.2 dev wlan-test metric 600 protocol 16",
        "-4 addr del 192.0.2.70/24 dev wlan-test",
    ]


def test_dhcp_route_conflict_rolls_back_earlier_route_and_address(
    dhcp_hook: DhcpHook,
) -> None:
    result = dhcp_hook.event_result(
        "bound",
        ip="192.0.2.70",
        mask="24",
        router="192.0.2.1 192.0.2.2",
        IP_REJECT_GATEWAY="192.0.2.2",
    )
    assert result.returncode != 0
    assert dhcp_hook.record("status") == cbor2.dumps(None)
    assert not (dhcp_hook.directory / "routes.cbor").exists()
    assert not (dhcp_hook.directory / "address.cbor").exists()
    assert dhcp_hook.trace.read_text().splitlines() == [
        "-4 addr add 192.0.2.70/24 broadcast + dev wlan-test",
        "-4 route add default via 192.0.2.1 dev wlan-test metric 600 protocol 16 onlink",
        "-4 route add default via 192.0.2.2 dev wlan-test metric 601 protocol 16 onlink",
        "-4 route del default via 192.0.2.1 dev wlan-test metric 600 protocol 16",
        "-4 addr del 192.0.2.70/24 dev wlan-test",
    ]


@pytest.mark.parametrize("damaged", ["address", "routes"])
@pytest.mark.parametrize("event", ["bound", "renew", "deconfig", "stop"])
def test_dhcp_preserves_unreadable_lease_record_and_reports_failure(
    dhcp_hook: DhcpHook, dhcp_tools: Path, damaged: str, event: str
) -> None:
    dhcp_hook.event("bound", ip="192.0.2.70", mask="24", router="192.0.2.1")
    record = dhcp_hook.directory / f"{damaged}.cbor"
    invalid = record.read_bytes() + b"\x00"
    record.write_bytes(invalid)

    result = dhcp_hook.event_result(event, ip="192.0.2.71", mask="24", router="192.0.2.2")

    assert result.returncode != 0
    assert record.read_bytes() == invalid
    assert dhcp_hook.record("status") == cbor2.dumps(None)
    status = run_process(
        [str(dhcp_tools / "status-reader"), str(dhcp_hook.directory / "status.cbor")],
        name="read failed Wi-Fi DHCP status",
        timeout=5,
        check=True,
    )
    assert status.stdout == "failed\n"
    trace = dhcp_hook.trace.read_text().splitlines()
    assert trace[:2] == [
        "-4 addr add 192.0.2.70/24 broadcast + dev wlan-test",
        "-4 route add default via 192.0.2.1 dev wlan-test metric 600 protocol 16 onlink",
    ]
    if damaged == "address":
        assert trace[2:] == [
            "-4 route del default via 192.0.2.1 dev wlan-test metric 600 protocol 16"
        ]
    else:
        assert trace[2:] == ["-4 addr del 192.0.2.70/24 dev wlan-test"]


@pytest.mark.parametrize(("rejected", "record"), [("address", "address"), ("route", "routes")])
def test_dhcp_stop_retains_record_when_resource_removal_fails(
    dhcp_hook: DhcpHook, rejected: str, record: str
) -> None:
    dhcp_hook.event("bound", ip="192.0.2.70", mask="24", router="192.0.2.1")
    original = dhcp_hook.record(record)

    result = dhcp_hook.event_result("stop", IP_REJECT_DELETE=rejected)

    assert result.returncode != 0
    assert dhcp_hook.record(record) == original
    assert dhcp_hook.record("status") == cbor2.dumps(None)
    dhcp_hook.event("stop")
    assert not list(dhcp_hook.directory.iterdir())


def test_dhcp_stop_retains_only_routes_that_could_not_be_removed(dhcp_hook: DhcpHook) -> None:
    dhcp_hook.event("bound", ip="192.0.2.70", mask="24", router="192.0.2.1 192.0.2.2")

    result = dhcp_hook.event_result(
        "stop",
        IP_REJECT_DELETE_GATEWAY="192.0.2.2",
    )

    assert result.returncode != 0
    assert dhcp_hook.record("routes") == cbor2.dumps([["default", "192.0.2.2", 601]])
    assert dhcp_hook.record("status") == cbor2.dumps(None)
    dhcp_hook.event("stop")
    assert not list(dhcp_hook.directory.iterdir())


@pytest.mark.parametrize(
    "failure",
    [
        {"IP_REJECT_DELETE": "route", "IP_ROUTE_MISSING": "1"},
        {"IP_REJECT_DELETE": "address", "IP_ADDRESS_MISSING": "1"},
        {"IP_DEVICE_MISSING": "1"},
    ],
    ids=["route-removed-on-link-down", "address-already-removed", "device-removed"],
)
def test_dhcp_stop_accepts_confirmed_absent_resources(
    dhcp_hook: DhcpHook, failure: dict[str, str]
) -> None:
    dhcp_hook.event("bound", ip="192.0.2.70", mask="24", router="192.0.2.1")

    dhcp_hook.event("stop", **failure)
    assert not list(dhcp_hook.directory.iterdir())
    dhcp_hook.event("stop", **failure)
    assert not list(dhcp_hook.directory.iterdir())


def test_dhcp_stop_does_not_broaden_a_missing_route_deletion(dhcp_hook: DhcpHook) -> None:
    dhcp_hook.event("bound", ip="192.0.2.70", mask="24", router="192.0.2.1")

    dhcp_hook.event("stop", IP_REJECT_DELETE="route", IP_ROUTE_MISSING="1")

    assert not list(dhcp_hook.directory.iterdir())
    deletes = [line for line in dhcp_hook.trace.read_text().splitlines() if "route del" in line]
    assert deletes == ["-4 route del default via 192.0.2.1 dev wlan-test metric 600 protocol 16"]


@pytest.mark.parametrize("resource", ["route", "address"])
def test_dhcp_stop_retains_record_if_absence_cannot_be_confirmed(
    dhcp_hook: DhcpHook, resource: str
) -> None:
    dhcp_hook.event("bound", ip="192.0.2.70", mask="24", router="192.0.2.1")
    record = "routes" if resource == "route" else "address"
    original = dhcp_hook.record(record)

    result = dhcp_hook.event_result("stop", IP_REJECT_DELETE=resource, IP_SHOW_ERROR="link")

    assert result.returncode != 0
    assert dhcp_hook.record(record) == original
    assert dhcp_hook.record("status") == cbor2.dumps(None)


@pytest.mark.parametrize(
    ("resource", "record", "message"),
    [
        ("route", "routes", "ip: RTNETLINK answers: No such process (retry)"),
        ("address", "address", "ip: RTNETLINK answers: Address not available (retry)"),
    ],
)
def test_dhcp_stop_does_not_treat_other_exit_two_errors_as_absence(
    dhcp_hook: DhcpHook, resource: str, record: str, message: str
) -> None:
    dhcp_hook.event("bound", ip="192.0.2.70", mask="24", router="192.0.2.1")
    original = dhcp_hook.record(record)

    result = dhcp_hook.event_result("stop", IP_REJECT_DELETE=resource, IP_DELETE_ERROR=message)

    assert result.returncode != 0
    assert dhcp_hook.record(record) == original
    assert dhcp_hook.record("status") == cbor2.dumps(None)


def test_dhcp_status_publication_failure_is_not_reported_as_bound(
    dhcp_hook: DhcpHook, dhcp_tools: Path
) -> None:
    dhcp_hook.event("bound", ip="192.0.2.70", mask="24", router="192.0.2.1")
    (dhcp_hook.directory / "status.cbor.new").mkdir()

    result = dhcp_hook.event_result("renew", ip="192.0.2.70", mask="24", router="192.0.2.1")

    assert result.returncode != 0
    assert not (dhcp_hook.directory / "status.cbor").exists()
    assert (dhcp_hook.directory / "status.cbor.error").exists()
    status = run_process(
        [str(dhcp_tools / "status-reader"), str(dhcp_hook.directory / "status.cbor")],
        name="read failed Wi-Fi DHCP publication",
        timeout=5,
        check=True,
    )
    assert status.stdout == "error\n"


def test_dhcp_stop_cleans_classless_routes_and_resolver_without_release(
    dhcp_hook: DhcpHook,
) -> None:
    offer = {
        "ip": "192.0.2.70",
        "mask": "24",
        "router": "192.0.2.1",
        "staticroutes": "198.51.100.0/24 0.0.0.0 0.0.0.0/0 192.0.2.2",
    }
    direct_gateway = "0.0.0.0"  # noqa: S104 -- A classless route without a gateway.
    dhcp_hook.event("bound", **offer)
    assert dhcp_hook.record("routes") == cbor2.dumps(
        [["198.51.100.0/24", direct_gateway, 600], ["0.0.0.0/0", "192.0.2.2", 601]]
    )
    dhcp_hook.event("renew", **offer)

    (dhcp_hook.directory / "status.cbor").unlink()
    (dhcp_hook.directory / "dns").touch()
    dhcp_hook.event("stop")
    assert not list(dhcp_hook.directory.iterdir())
    assert dhcp_hook.trace.read_text().splitlines() == [
        "-4 addr add 192.0.2.70/24 broadcast + dev wlan-test",
        "-4 route add 198.51.100.0/24 dev wlan-test scope link metric 600 protocol 16",
        "-4 route add 0.0.0.0/0 via 192.0.2.2 dev wlan-test metric 601 protocol 16 onlink",
        "-4 route del 198.51.100.0/24 dev wlan-test scope link metric 600 protocol 16",
        "-4 route del 0.0.0.0/0 via 192.0.2.2 dev wlan-test metric 601 protocol 16",
        "-4 addr del 192.0.2.70/24 dev wlan-test",
        "resolvconf -f -d fplinux-wifi.wlan-test",
    ]


@pytest.mark.parametrize(
    ("document", "expected"),
    [
        (None, "absent\n"),
        (cbor2.dumps(None), "failed\n"),
        (cbor2.dumps(["192.0.2.70"]), "bound 192.0.2.70\n"),
        (cbor2.dumps(["192.0.2.70", False]), "invalid\n"),
        (cbor2.dumps([b"192.0.2.70"]), "invalid\n"),
        (cbor2.dumps(["192.0.2.70\x00bad"]), "invalid\n"),
        (cbor2.dumps(["192.0.2.70"]) + cbor2.dumps(None), "invalid\n"),
    ],
    ids=["absent", "failed", "bound", "arity", "type", "embedded-nul", "trailing-data"],
)
def test_dhcp_status_distinguishes_waiting_failure_and_malformed_records(
    tmp_path: Path, dhcp_tools: Path, document: bytes | None, expected: str
) -> None:
    status = tmp_path / "status.cbor"
    if document is not None:
        status.write_bytes(document)
    result = run_process(
        [str(dhcp_tools / "status-reader"), str(status)],
        name="read Session Wi-Fi DHCP status",
        timeout=5,
        check=True,
    )
    assert result.stdout == expected
