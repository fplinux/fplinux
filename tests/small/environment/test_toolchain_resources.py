# SPDX-License-Identifier: GPL-2.0-only
"""Host resource selection with controlled Linux observations."""

from __future__ import annotations

import os
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.environment import toolchain_resources as resources

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture
def host(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    monkeypatch.setattr(resources, "_MEMINFO", tmp_path / "meminfo")
    monkeypatch.setattr(resources, "_CGROUP", tmp_path / "cgroup")
    monkeypatch.setattr(resources, "_CGROUP_ROOT", tmp_path / "sys")
    monkeypatch.setattr(os, "process_cpu_count", lambda: 32)
    return tmp_path


def set_memory(host: Path, total_mib: int, available_mib: int) -> None:
    (host / "meminfo").write_text(
        f"MemTotal: {total_mib * 1024} kB\nMemAvailable: {available_mib * 1024} kB\n",
        encoding="ascii",
    )


def test_large_host_scales_and_reserves_memory(host: Path) -> None:
    set_memory(host, 23552, 20000)
    assert resources.toolchain_resources() == (6, 16384)


@pytest.mark.parametrize(
    ("cpus", "memory", "expected"),
    [
        (1, (8192, 7000), (1, 10240)),
        (2, (4096, 3000), (1, 10240)),
        (32, (2048, 1024), (1, 10240)),
    ],
)
def test_small_hosts_use_one_job(
    host: Path,
    monkeypatch: pytest.MonkeyPatch,
    cpus: int,
    memory: tuple[int, int],
    expected: tuple[int, int],
) -> None:
    set_memory(host, *memory)
    monkeypatch.setattr(os, "process_cpu_count", lambda: cpus)
    assert resources.toolchain_resources() == expected


def test_transient_memory_pressure_does_not_shrink_legacy_box(host: Path) -> None:
    set_memory(host, 16384, 3000)
    assert resources.toolchain_resources() == (1, 10240)
    assert resources.toolchain_resources(memory_mib=32768) == (1, 32768)


def test_explicit_values_are_independent(host: Path) -> None:
    set_memory(host, 23552, 20000)
    assert resources.toolchain_resources(memory_mib=8192) == (2, 8192)
    assert resources.toolchain_resources(jobs=6) == (6, 16384)
    assert resources.toolchain_resources(jobs=99) == (99, 17056)


def test_two_overrides_do_not_probe(monkeypatch: pytest.MonkeyPatch) -> None:
    def fail() -> None:
        message = "unexpected host probe"
        raise AssertionError(message)

    monkeypatch.setattr(resources, "_cgroup_directories", fail)
    assert resources.toolchain_resources(jobs=3, memory_mib=1234) == (3, 1234)


def test_missing_observations_use_legacy_fallback(
    host: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    assert not (host / "meminfo").exists()
    monkeypatch.setattr(os, "process_cpu_count", lambda: None)
    monkeypatch.setattr(os, "cpu_count", lambda: None)
    assert resources.toolchain_resources() == (2, 10240)


def test_missing_memory_keeps_legacy_concurrency_on_large_cpu_host(host: Path) -> None:
    assert not (host / "meminfo").exists()
    assert resources.toolchain_resources() == (2, 10240)
    assert resources.toolchain_resources(memory_mib=16384) == (6, 16384)


def test_cgroup_ancestor_limits_cpu_and_memory(host: Path) -> None:
    set_memory(host, 32768, 28000)
    (host / "cgroup").write_text("0::/user.slice/session.scope\n", encoding="ascii")
    parent = host / "sys/user.slice"
    (parent / "session.scope").mkdir(parents=True)
    (parent / "cpu.max").write_text("250000 100000\n", encoding="ascii")
    (parent / "memory.max").write_text("12884901888\n", encoding="ascii")
    (parent / "memory.current").write_text("2147483648\n", encoding="ascii")
    assert resources.toolchain_resources() == (2, 10240)


def test_cgroup_limit_bounds_memory_when_usage_is_unavailable(host: Path) -> None:
    set_memory(host, 32768, 28000)
    (host / "cgroup").write_text("0::/\n", encoding="ascii")
    root = host / "sys"
    root.mkdir()
    (root / "memory.max").write_text("8589934592\n", encoding="ascii")
    assert resources.toolchain_resources() == (1, 10240)
