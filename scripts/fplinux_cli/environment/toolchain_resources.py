# SPDX-License-Identifier: GPL-2.0-only
"""Select host resources for the toolchain build."""

from __future__ import annotations

import os
from pathlib import Path

_MEMINFO = Path("/proc/meminfo")
_CGROUP = Path("/proc/self/cgroup")
_CGROUP_ROOT = Path("/sys/fs/cgroup")
_MIB = 1024 * 1024


def _read(path: Path) -> str:
    try:
        return path.read_text(encoding="ascii")
    except OSError, UnicodeError:
        return ""


def _cgroup_directories() -> list[Path]:
    for line in _read(_CGROUP).splitlines():
        if line.startswith("0::"):
            relative = Path(line[3:].lstrip("/"))
            if ".." in relative.parts:
                break
            current = _CGROUP_ROOT / relative
            return [current, *current.parents[: len(relative.parts)]]
    return []


def _cpu_count(cgroups: list[Path]) -> int | None:
    count = os.process_cpu_count() or os.cpu_count()
    for directory in cgroups:
        fields = _read(directory / "cpu.max").split()
        if len(fields) != 2:
            continue
        try:
            quota, period = int(fields[0]), int(fields[1])
        except ValueError:
            continue
        if quota > 0 and period > 0:
            limit = max(1, quota // period)
            count = min(count, limit) if count else limit
    return count


def _memory(cgroups: list[Path]) -> tuple[int, int] | None:
    values: dict[str, int] = {}
    for line in _read(_MEMINFO).splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[0] in {"MemTotal:", "MemAvailable:"}:
            try:
                if fields[2] == "kB":
                    values[fields[0]] = int(fields[1]) // 1024
            except ValueError:
                continue
    total = values.get("MemTotal:", 0)
    available = values.get("MemAvailable:", -1)
    if total <= 0 or available < 0:
        return None
    for directory in cgroups:
        try:
            limit = int(_read(directory / "memory.max"))
        except ValueError:
            continue
        if limit <= 0:
            continue
        total = min(total, limit // _MIB)
        try:
            current = int(_read(directory / "memory.current"))
        except ValueError:
            continue
        if current >= 0:
            available = min(available, max(0, (limit - current) // _MIB))
    return total, available


def toolchain_resources(
    *, jobs: int | None = None, memory_mib: int | None = None
) -> tuple[int, int]:
    """Choose compile jobs and box memory; explicit positive values take precedence.

    The estimate reserves 2 GiB or one eighth of RAM, whichever is larger.
    The box limit is at least the legacy 10 GiB: it is a ceiling, not a
    reservation, and Linux still enforces actual host and cgroup limits.
    Concurrency uses current headroom, estimated as 4 GiB plus 2 GiB per job,
    capped at eight jobs.
    Cgroup v2 limits at the process directory and its ancestors are considered
    on the standard mount. These estimates cannot guarantee an OOM-free build.
    """
    if jobs is not None and memory_mib is not None:
        return jobs, memory_mib

    cgroups = _cgroup_directories()
    cpus = _cpu_count(cgroups) if jobs is None else None
    memory = _memory(cgroups)
    if memory is None:
        budget = 10240
        headroom = None
    else:
        total, available = memory
        reserve = max(2048, total // 8)
        headroom = max(0, min(total, available) - reserve)
        budget = headroom

    if jobs is None:
        cpu_jobs = min(8, max(1, cpus - 1 if cpus and cpus >= 4 else cpus or 2))
        if headroom is None:
            job_budget = memory_mib if memory_mib is not None else budget
            if memory_mib is None:
                cpu_jobs = min(cpu_jobs, 2)
        else:
            job_budget = min(headroom, memory_mib) if memory_mib is not None else headroom
        jobs = min(cpu_jobs, max(1, (job_budget - 4096) // 2048))

    if memory_mib is None:
        memory_mib = max(10240, min(budget, 4096 + 2048 * jobs))
    return jobs, memory_mib
