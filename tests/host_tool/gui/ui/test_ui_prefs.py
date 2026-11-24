# SPDX-License-Identifier: GPL-2.0-only
"""Host preferences file format, atomic replacement and sync failures."""

from __future__ import annotations

from pathlib import Path
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator


@pytest.fixture(scope="module")
def preferences_executable(tmp_path_factory: pytest.TempPathFactory) -> Iterator[Path]:
    """Reuse the linked peer while each run owns a separate preferences directory."""
    with c_build_directory(tmp_path_factory, "ui-preferences") as directory:
        executable = directory / "preferences"
        compile_c(
            executable,
            [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(ROOT / "include/fplinux"),
                str(Path(__file__).with_name("fplinux-ui-prefs.c")),
                str(ROOT / "lib/fplinux/fplinux-ui-prefs.c"),
                str(ROOT / "lib/fplinux/fplinux-utf8.c"),
                "-Wl,--wrap=fsync",
                "-Wl,--wrap=mkdir",
                "-Wl,--wrap=fchmod",
                "-Wl,--wrap=mkostemp",
                "-Wl,--wrap=fflush",
                "-Wl,--wrap=fclose",
                "-Wl,--wrap=rename",
                "-Wl,--wrap=fopen",
            ],
            name="compile UI preferences harness",
        )
        yield executable


def test_preferences_round_trip_validation_and_durable_save(
    tmp_path: Path, preferences_executable: Path
) -> None:
    state = tmp_path / "state"
    state.mkdir()
    result = run_process(
        [str(preferences_executable), str(state)],
        name="run UI preferences harness",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-ui-prefs: OK\n"
    reported = [
        int(line.rsplit(":", 2)[1])
        for line in result.stderr.splitlines()
        if line.endswith("malformed preference ignored")
    ]
    assert reported == [2, 3, 4, 5, 6, 7, 11]


@pytest.mark.parametrize("scenario", ["typed-reset", "candidate-sync"])
def test_preferences_typed_reset_and_candidate_retry(
    tmp_path: Path, preferences_executable: Path, scenario: str
) -> None:
    result = run_process(
        [str(preferences_executable), str(tmp_path), scenario],
        name=f"run UI preferences {scenario}",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-ui-prefs: OK\n"


@pytest.mark.parametrize("operation", ["mkdir", "fchmod"])
def test_preferences_read_existing_store_without_metadata_writes(
    tmp_path: Path, preferences_executable: Path, operation: str
) -> None:
    state = tmp_path / "state"
    state.mkdir()
    result = run_process(
        [str(preferences_executable), str(state), f"read-only-{operation}"],
        name="read existing UI preferences without metadata writes",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-ui-prefs: OK\n"


def test_preferences_missing_directory_keeps_values_in_memory_until_save(
    tmp_path: Path, preferences_executable: Path
) -> None:
    state = tmp_path / "state"
    state.mkdir()
    result = run_process(
        [str(preferences_executable), str(state), "missing-directory"],
        name="open UI preferences before its directory exists",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-ui-prefs: OK\n"


@pytest.mark.parametrize("failure", ["access", "io"])
def test_preferences_read_error_keeps_existing_store(
    tmp_path: Path, preferences_executable: Path, failure: str
) -> None:
    state = tmp_path / "state"
    state.mkdir()
    result = run_process(
        [str(preferences_executable), str(state), f"read-error-{failure}"],
        name="reject unreadable UI preferences without replacing them",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-ui-prefs: OK\n"


@pytest.mark.parametrize("operation", ["temporary", "flush", "file-sync", "close", "rename"])
def test_preferences_failure_before_publication_retains_file_and_retry(
    tmp_path: Path, preferences_executable: Path, operation: str
) -> None:
    state = tmp_path / "state"
    state.mkdir()
    result = run_process(
        [str(preferences_executable), str(state), f"save-error-{operation}"],
        name="retain UI preferences before a failed publication",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-ui-prefs: OK\n"


def test_preferences_directory_sync_retry_keeps_published_file(
    tmp_path: Path, preferences_executable: Path
) -> None:
    state = tmp_path / "state"
    state.mkdir()
    result = run_process(
        [str(preferences_executable), str(state), "directory-sync-retry"],
        name="finish UI preferences synchronization without republishing",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-ui-prefs: OK\n"


def test_preferences_new_directory_sync_retry_retains_parent_publication(
    tmp_path: Path, preferences_executable: Path
) -> None:
    state = tmp_path / "state"
    state.mkdir()
    result = run_process(
        [str(preferences_executable), str(state), "new-directory-sync-retry"],
        name="finish UI preferences parent directory synchronization",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-ui-prefs: OK\n"


def test_preferences_pending_sync_saves_latest_values(
    tmp_path: Path, preferences_executable: Path
) -> None:
    state = tmp_path / "state"
    state.mkdir()
    result = run_process(
        [str(preferences_executable), str(state), "pending-sync-latest"],
        name="save latest UI preferences while synchronization is pending",
        timeout=10,
        check=True,
    )
    assert result.stdout == "fplinux-ui-prefs: OK\n"
