# SPDX-License-Identifier: GPL-2.0-only
"""Session station requests against an isolated supplicant D-Bus peer."""

from __future__ import annotations

from typing import TYPE_CHECKING

import cbor2
import pytest

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path

GLOBALS = [["update_config", b"1"], ["p2p_disabled", b"1"]]


def run_station_peer(
    tmp_path: Path, scenario: str, *, saved: bytes = b"", mode: int = 0o600
) -> Path:
    executable = tmp_path / "wifi-station-peer"
    config_directory = tmp_path / "wifi"
    config_directory.mkdir(mode=0o700)
    config = config_directory / "profiles.cbor"
    if saved:
        config.touch(mode=0o600)
        config.write_bytes(saved)
        config.chmod(mode)
    processes = tmp_path / "processes"
    processes.mkdir()
    session = ROOT / "alpine/aports/fplinux-session"
    dbus = run_process(
        ["pkg-config", "--cflags", "--libs", "dbus-1"],
        name="resolve the station D-Bus dependency",
        timeout=10,
        check=True,
    ).stdout.split()
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{session}",
            f"-I{ROOT / 'include/fplinux'}",
            str(ROOT / "tests/host_tool/gui/session/wifi-station-peer.c"),
            str(session / "session-wifi-station.c"),
            str(session / "session-wifi-store.c"),
            str(ROOT / "lib/fplinux/fplinux-utf8.c"),
            "-Wl,--wrap=opendir",
            "-Wl,--wrap=stat",
            *dbus,
            "-ltinycbor",
        ],
        name="compile the station D-Bus peer",
    )
    run_process(
        ["dbus-run-session", "--", str(executable), str(config), str(processes), scenario],
        name=f"check station {scenario}",
        timeout=15,
        check=True,
    )
    return config


def test_cancelled_wifi_request_cannot_publish_a_profile(tmp_path: Path) -> None:
    published = run_station_peer(tmp_path, "cancel").read_bytes()
    globals_, profiles = cbor2.loads(published)
    assert globals_ == [*GLOBALS, ["country", b"US"]]
    assert len(profiles) == 1
    profile_id, ssid, hidden, fields = profiles[0]
    assert isinstance(profile_id, int)
    assert profile_id > 0
    assert ssid == b"test"
    assert hidden is True
    assert ["psk", b'"accepted-pass"'] in fields
    assert b"rejected-pass" not in published
    assert not any(name == "disabled" for name, _ in fields)


def test_station_can_claim_unmanaged_wifi_without_network_namespaces(tmp_path: Path) -> None:
    run_station_peer(tmp_path, "no-netns")


def test_saved_hidden_binary_ssid_is_disabled_in_supplicant_config(tmp_path: Path) -> None:
    profile = [0x23, b"\x00\xffA", True, [["key_mgmt", b"WPA-PSK"]]]
    run_station_peer(tmp_path, "loaded", saved=cbor2.dumps([GLOBALS, [profile]]))


def test_station_reads_and_forgets_saved_profiles_without_radio(tmp_path: Path) -> None:
    first = [0x23, b"Secret lab", True, [["key_mgmt", b"WPA-PSK"]]]
    second = [0x42, "Café".encode(), False, [["key_mgmt", b"WPA-PSK"]]]
    config = run_station_peer(tmp_path, "offline", saved=cbor2.dumps([GLOBALS, [first, second]]))
    assert config.read_bytes() == bytes.fromhex(
        "82 82 82 6d 75 70 64 61 74 65 5f 63 6f 6e 66 69 67 41 31 "
        "82 6c 70 32 70 5f 64 69 73 61 62 6c 65 64 41 31 81 84 18 "
        "42 45 43 61 66 c3 a9 f4 81 82 68 6b 65 79 5f 6d 67 6d 74 "
        "47 57 50 41 2d 50 53 4b"
    )
    assert config.stat().st_mode & 0o777 == 0o600


def test_station_reads_saved_profiles_without_radio_or_writes(tmp_path: Path) -> None:
    profile = [0x23, b"Secret lab", True, [["psk", b'"password"']]]
    data = cbor2.dumps([GLOBALS, [profile]])
    config = run_station_peer(tmp_path, "offline-readonly", saved=data)
    assert config.read_bytes() == data
    assert config.stat().st_mode & 0o777 == 0o600


@pytest.mark.parametrize(
    "data",
    [
        b"network={\n}\n",
        cbor2.dumps([GLOBALS, [[1, b"test", False, [["disabled", b"0"]]]]]),
        cbor2.dumps([GLOBALS, [[1, b"test", False, []]]]) + b"\x00",
        cbor2.dumps([GLOBALS, [[1, "test", False, []]]]),
    ],
)
def test_malformed_primary_file_is_not_used_or_replaced(tmp_path: Path, data: bytes) -> None:
    config = run_station_peer(tmp_path, "offline-invalid", saved=data)
    assert config.read_bytes() == data


def test_missing_primary_file_is_an_empty_saved_list(tmp_path: Path) -> None:
    config = run_station_peer(tmp_path, "offline-empty")
    assert not config.exists()


def test_offline_forget_does_not_replace_a_newly_corrupted_file(tmp_path: Path) -> None:
    profile = [0x23, b"Secret lab", False, [["psk", b'"password"']]]
    config = run_station_peer(tmp_path, "offline-changed", saved=cbor2.dumps([GLOBALS, [profile]]))
    assert config.read_bytes() == b"corrupt"
    assert config.stat().st_mode & 0o777 == 0o600


def test_offline_rejects_profiles_with_insecure_mode_without_modifying_them(
    tmp_path: Path,
) -> None:
    data = cbor2.dumps([GLOBALS, [[0x23, b"test", False, []]]])
    config = run_station_peer(tmp_path, "offline-invalid", saved=data, mode=0o644)
    assert config.read_bytes() == data
    assert config.stat().st_mode & 0o777 == 0o644


def test_malformed_primary_file_rejects_acquire(tmp_path: Path) -> None:
    data = cbor2.dumps([GLOBALS, [[1, "test", False, []]]])
    config = run_station_peer(tmp_path, "invalid", saved=data)
    assert config.read_bytes() == data
