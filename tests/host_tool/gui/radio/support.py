# SPDX-License-Identifier: GPL-2.0-only
"""Shared state and process control for the actual FM Radio native tests."""

from __future__ import annotations

import os
import tempfile
from pathlib import Path
from typing import TYPE_CHECKING, cast

import cbor2

from tests import ROOT
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Sequence

APP_ID = "org.fplinux.radio"


def preferences_path(state_home: Path) -> Path:
    return state_home / "fplinux" / APP_ID / "preferences"


def seed_preferences(
    state_home: Path,
    *,
    stations: Sequence[tuple[int, str, bool | None]] = (),
    last_frequency: int = 0,
    arrows: int = 0,
    first_scan_attempted: int = 0,
) -> Path:
    """Write the current preference map; a missing personal flag is legacy."""
    path = preferences_path(state_home)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.parent.chmod(0o700)
    values: dict[str, object] = {
        "last_frequency": last_frequency,
        "station_count": len(stations),
        "arrow_mode": arrows,
        "first_scan_attempted": first_scan_attempted,
    }
    for index, (frequency, name, personal) in enumerate(stations):
        values[f"station.{index}.frequency"] = frequency
        if name:
            values[f"station.{index}.name"] = name
        if personal is not None:
            values[f"station.{index}.personal"] = int(personal)
    path.write_bytes(cbor2.dumps(values))
    path.chmod(0o600)
    return path


def read_preferences(state_home: Path) -> dict[str, object]:
    return cast("dict[str, object]", cbor2.loads(preferences_path(state_home).read_bytes()))


def _as_int(value: object) -> int:
    assert isinstance(value, int)
    return value


def stations(preferences: dict[str, object]) -> list[dict[str, object]]:
    count = _as_int(preferences.get("station_count", 0))
    result: list[dict[str, object]] = []
    for index in range(count):
        name = preferences.get(f"station.{index}.name", "")
        assert isinstance(name, str)
        result.append(
            {
                "frequency": _as_int(preferences[f"station.{index}.frequency"]),
                "name": name,
                "personal": _as_int(preferences.get(f"station.{index}.personal", 1)),
            }
        )
    return result


def run_peer(  # noqa: PLR0913 -- native resources and scenario options.
    native: Path,
    state_home: Path,
    workspace: Path,
    scenario: str,
    *,
    languages: Path,
    locale: str = "en",
    theme: str = "light",
    play_frequency: int | None = None,
    marker: Path | None = None,
    unsynced: Path | None = None,
    metrics: Path | None = None,
    capture_dir: Path | None = None,
) -> str:
    environment = {
        "HOME": str(workspace),
        "XDG_STATE_HOME": str(state_home),
        "FPLINUX_TEST_KEYPAD": str(ROOT / "tests/host_tool/gui/screens/keypad.xkb"),
        "FPLINUX_TEST_RADIO_SOCKET": str(workspace / "radio.sock"),
        "FPLINUX_UI_LOCALE_DIRECTORY": str(native / "locale"),
        "FPLINUX_RADIO_LANGUAGE_DIRECTORY": str(languages),
    }
    if play_frequency is not None:
        environment["FPLINUX_TEST_PLAY_FREQUENCY"] = str(play_frequency)
    if marker is not None:
        environment["FPLINUX_RADIO_SAVE_FAILURE"] = str(marker)
    if unsynced is not None:
        environment["FPLINUX_RADIO_SAVE_UNSYNCED"] = str(unsynced)
    if metrics is not None:
        environment["FPLINUX_RADIO_METRICS_FILE"] = str(metrics)
    if capture_dir is not None:
        environment["FPLINUX_TEST_CAPTURE_DIR"] = str(capture_dir)
        capture_dir.mkdir(parents=True, exist_ok=True)
    workspace.mkdir(parents=True, exist_ok=True)
    result = run_process(
        [
            str(native / "radio-state-peer"),
            str(native / "fplinux-fm-radio"),
            str(workspace / "session.sock"),
            str(workspace / "radio.sock"),
            str(ROOT / "tests/host_tool/gui/screens/keypad.xkb"),
            scenario,
            locale,
            theme,
        ],
        name=f"actual FM Radio {scenario} in {locale}/{theme}",
        env=environment,
        timeout=20,
        check=True,
    )
    return result.stdout


def run_capture(  # noqa: PLR0913 -- native resources and display options.
    native: Path,
    state_home: Path,
    workspace: Path,
    screen: tuple[int, int],
    scenario: str,
    *,
    languages: Path,
    locale: str = "en",
    theme: str = "light",
    play_frequency: int | None = None,
) -> str:
    environment = {
        "HOME": str(workspace),
        "XDG_STATE_HOME": str(state_home),
        "FPLINUX_TEST_KEYPAD": str(ROOT / "tests/host_tool/gui/screens/keypad.xkb"),
        "FPLINUX_UI_LOCALE_DIRECTORY": str(native / "locale"),
        "FPLINUX_RADIO_LANGUAGE_DIRECTORY": str(languages),
        "FPLINUX_RADIO_METRICS_FILE": str(workspace / "metrics.json"),
    }
    if play_frequency is not None:
        environment["FPLINUX_TEST_PLAY_FREQUENCY"] = str(play_frequency)
    workspace.mkdir(parents=True, exist_ok=True)
    (workspace / "captures").mkdir(exist_ok=True)
    width, height = screen
    with tempfile.TemporaryDirectory(prefix="fmradio-") as sockets:
        session_path = Path(sockets) / "session.sock"
        radio_path = Path(sockets) / "radio.sock"
        environment["FPLINUX_TEST_RADIO_SOCKET"] = str(radio_path)
        result = run_process(
            [
                str(native / "radio-screens"),
                str(native / "fplinux-fm-radio"),
                str(width),
                str(height),
                str(ROOT / "tests/host_tool/gui/screens/keypad.xkb"),
                str(session_path),
                str(radio_path),
                str(workspace / "captures"),
                scenario,
                locale,
                theme,
            ],
            name=f"actual FM Radio {scenario} at {width}x{height} in {locale}/{theme}",
            env=environment,
            timeout=30,
            check=True,
        )
    log_root = os.environ.get("FPLINUX_LOG_ROOT")
    metrics = workspace / "metrics.json"
    if log_root and metrics.exists():
        destination = (
            Path(log_root) / "radio-metrics" / f"{width}x{height}-{locale}-{theme}-{scenario}.json"
        )
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(metrics.read_bytes())
    return result.stdout
