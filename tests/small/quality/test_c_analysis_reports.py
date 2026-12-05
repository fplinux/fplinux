# SPDX-License-Identifier: GPL-2.0-only
"""Retain native analyzer evidence in the public command's log directory."""

from __future__ import annotations

import asyncio
import os
import signal
import subprocess
import sys
import time
from contextlib import suppress
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.common import ROOT
from fplinux_cli.quality import userspace_c
from fplinux_cli.reporting.run import RunReporter

if TYPE_CHECKING:
    from pathlib import Path


@pytest.mark.parametrize("failed", [False, True], ids=["success", "analyzer-failure"])
def test_command_logs_retain_c_reports_after_success_and_failure(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, *, failed: bool
) -> None:
    log_root = tmp_path / "logs"
    monkeypatch.delenv("FPLINUX_SCAN_BUILD_DIR", raising=False)
    monkeypatch.setenv("FPLINUX_LOG_ROOT", str(log_root))

    def analyze(output: Path, sources: list[str]) -> None:
        assert sources == ["native.c"]
        output.mkdir(parents=True)
        (output / "report.html").write_text("native analysis evidence\n", encoding="utf-8")
        if failed:
            message = "native analyzer reported a defect"
            raise RuntimeError(message)

    monkeypatch.setattr(userspace_c, "run_userspace_analysis", analyze)
    if failed:
        with pytest.raises(RuntimeError, match="native analyzer reported a defect"):
            userspace_c.check_userspace_c(["native.c"])
    else:
        userspace_c.check_userspace_c(["native.c"])

    assert (log_root / "c-analysis/report.html").read_bytes() == b"native analysis evidence\n"


@pytest.mark.parametrize("failed", [False, True], ids=["success", "analyzer-failure"])
def test_analysis_runs_each_source_and_reports_failures(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, *, failed: bool
) -> None:
    tools = tmp_path / "tools"
    tools.mkdir()
    analyzer = tools / "scan-build"
    analyzer.write_text(
        """#!/bin/sh
report=$4
shift 4
for argument do
    case "$argument" in
        *.c) source=$argument ;;
    esac
done
printf '%s\\n' "$report" > "$TEST_ROOT/$source"
if [ "$source" = a.c ] && [ "$TEST_FAIL" = 1 ]; then exit 7; fi
""",
        encoding="utf-8",
    )
    analyzer.chmod(0o755)
    monkeypatch.setenv("PATH", f"{tools}:{os.environ['PATH']}")
    monkeypatch.setenv("TEST_ROOT", str(tmp_path))
    monkeypatch.setenv("TEST_FAIL", "1" if failed else "0")
    monkeypatch.setattr(os, "process_cpu_count", lambda: 2)

    if failed:
        with pytest.raises(subprocess.CalledProcessError) as error:
            userspace_c.run_userspace_analysis(tmp_path / "output", ["a.c"])
        assert error.value.returncode == 7
    else:
        userspace_c.run_userspace_analysis(tmp_path / "output", ["a.c", "b.c", "c.c"])

    reports = {
        (tmp_path / name).read_text(encoding="utf-8").strip()
        for name in (("a.c",) if failed else ("a.c", "b.c", "c.c"))
    }
    assert len(reports) == (1 if failed else 3)


def test_analysis_starts_next_source_when_one_worker_finishes(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    analyzer = tmp_path / "scan-build"
    analyzer.write_text(
        """#!/bin/sh
for argument do
    case "$argument" in *.c) source=$argument ;; esac
done
if [ "$source" = a.c ]; then
    : > "$TEST_ROOT/first-started"
    for attempt in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
        [ -f "$TEST_ROOT/third-started" ] && exit 0
        sleep 0.1
    done
    exit 9
fi
if [ "$source" = b.c ]; then
    for attempt in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
        [ -f "$TEST_ROOT/first-started" ] && exit 0
        sleep 0.1
    done
    exit 9
fi
: > "$TEST_ROOT/third-started"
""",
        encoding="utf-8",
    )
    analyzer.chmod(0o755)
    monkeypatch.setenv("PATH", f"{tmp_path}:{os.environ['PATH']}")
    monkeypatch.setenv("TEST_ROOT", str(tmp_path))
    monkeypatch.setattr(os, "process_cpu_count", lambda: 2)

    userspace_c.run_userspace_analysis(tmp_path / "output", ["a.c", "b.c", "c.c"])

    assert (tmp_path / "third-started").exists()


def test_analysis_reports_first_source_failure_after_in_flight_work(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    first_started = asyncio.Event()
    second_finished = asyncio.Event()
    started: list[str] = []

    async def analyze(command: list[str]) -> int:
        source = command[-3]
        started.append(source)
        if source == "a.c":
            first_started.set()
            await second_finished.wait()
            return 7
        if source == "b.c":
            await first_started.wait()
            second_finished.set()
            return 8
        return 0

    monkeypatch.setattr(userspace_c, "_analyze_one", analyze)
    monkeypatch.setattr(os, "process_cpu_count", lambda: 2)

    with pytest.raises(subprocess.CalledProcessError) as error:
        userspace_c.run_userspace_analysis(tmp_path / "output", ["a.c", "b.c", "c.c"])

    assert error.value.returncode == 7
    assert started == ["a.c", "b.c"]


def test_analysis_timeout_stops_batch_and_does_not_start_next(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    analyzer = tmp_path / "scan-build"
    analyzer.write_text(
        "#!/bin/sh\nprintf '%s\\n' started >> \"$TEST_ROOT/started\"\n"
        "printf 'before timeout stdout\\n'\nprintf 'before timeout stderr\\n' >&2\nsleep 30\n",
        encoding="utf-8",
    )
    analyzer.chmod(0o755)
    monkeypatch.setenv("PATH", f"{tmp_path}:{os.environ['PATH']}")
    monkeypatch.setenv("TEST_ROOT", str(tmp_path))
    monkeypatch.setattr(os, "process_cpu_count", lambda: 2)
    monkeypatch.setattr(userspace_c, "_ANALYZER_TIMEOUT", 0.2)

    with pytest.raises(SystemExit, match="command timed out"):
        userspace_c.run_userspace_analysis(tmp_path / "output", ["a.c", "b.c", "c.c"])

    assert (tmp_path / "started").read_text(encoding="utf-8").splitlines() == [
        "started",
        "started",
    ]
    captured = capsys.readouterr()
    assert captured.out.count("before timeout stdout\n") == 2
    assert captured.err.count("before timeout stderr\n") == 2


def test_analysis_logs_timeout_when_earlier_source_failed(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    analyzer = tmp_path / "scan-build"
    analyzer.write_text(
        """#!/bin/sh
for argument do
    case "$argument" in *.c) source=$argument ;; esac
done
if [ "$source" = a.c ]; then exit 7; fi
printf 'before timeout\\n'
exec sleep 30
""",
        encoding="utf-8",
    )
    analyzer.chmod(0o755)
    monkeypatch.setenv("PATH", f"{tmp_path}:{os.environ['PATH']}")
    monkeypatch.setattr(os, "process_cpu_count", lambda: 2)
    monkeypatch.setattr(userspace_c, "_ANALYZER_TIMEOUT", 0.5)
    reporter = RunReporter("test", tmp_path / "logs", "logs", verbose=False)

    with pytest.raises(SystemExit) as error, reporter.stage("c-analysis", show_tail=False):
        userspace_c.run_userspace_analysis(tmp_path / "output", ["a.c", "b.c"])

    assert error.value.code == 7
    log = (tmp_path / "logs/01-c-analysis.log").read_text(encoding="utf-8")
    assert "before timeout\n" in log
    assert log.count("command timed out after") == 1
    assert " b.c -o " in log


def test_interrupt_during_process_creation_drains_and_reaps_analyzer(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    analyzer = tmp_path / "analyzer"
    analyzer.write_text(
        "#!/bin/sh\nprintf 'startup stdout\\n'\nprintf 'startup stderr\\n' >&2\n"
        ': > "$TEST_ROOT/ready"\nexec sleep 30\n',
        encoding="utf-8",
    )
    analyzer.chmod(0o755)
    monkeypatch.setenv("TEST_ROOT", str(tmp_path))
    create_process = asyncio.create_subprocess_exec
    created = asyncio.Event()
    release = asyncio.Event()
    processes: list[asyncio.subprocess.Process] = []
    reaped: list[bool] = []

    async def delayed_creation(
        *args: str, cwd: Path, stdout: int, stderr: int, start_new_session: bool
    ) -> asyncio.subprocess.Process:
        process = await create_process(
            *args, cwd=cwd, stdout=stdout, stderr=stderr, start_new_session=start_new_session
        )
        processes.append(process)
        created.set()
        await release.wait()
        return process

    monkeypatch.setattr(asyncio, "create_subprocess_exec", delayed_creation)

    async def interrupt() -> None:
        task = asyncio.create_task(
            userspace_c._analyze_commands([[str(analyzer)]], [], 1)  # noqa: SLF001
        )
        try:
            async with asyncio.timeout(10):
                await created.wait()
                while not (tmp_path / "ready").exists():  # noqa: ASYNC110 -- readiness file is written by the analyzer process.
                    await asyncio.sleep(0.01)
            task.cancel()
            release.set()
            with pytest.raises(asyncio.CancelledError):
                await task
        finally:
            release.set()
            if not task.done():
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)
            for process in processes:
                reaped.append(process.returncode is not None)
                if process.returncode is None:
                    with suppress(ProcessLookupError):
                        os.killpg(process.pid, signal.SIGKILL)
                    await process.communicate()

    asyncio.run(interrupt())

    captured = capsys.readouterr()
    assert "startup stdout\n" in captured.out
    assert "startup stderr\n" in captured.err
    assert reaped == [True]


def test_interrupt_retains_both_analyzers_stage_output(tmp_path: Path) -> None:
    analyzer = tmp_path / "scan-build"
    analyzer.write_text(
        """#!/bin/sh
for argument do
    case "$argument" in *.c) source=$argument ;; esac
done
printf 'stdout %s\\n' "$source"
printf 'stderr %s\\n' "$source" >&2
: > "$TEST_ROOT/$source"
exec sleep 30
""",
        encoding="utf-8",
    )
    analyzer.chmod(0o755)
    environment = os.environ | {
        "PATH": f"{tmp_path}:{os.environ['PATH']}",
        "PYTHONPATH": str(ROOT / "scripts"),
        "TEST_ROOT": str(tmp_path),
    }
    entrypoint = """
import os
from pathlib import Path
from fplinux_cli.quality import userspace_c
from fplinux_cli.reporting.run import RunReporter, run_entrypoint
root = Path(os.environ["TEST_ROOT"])
os.process_cpu_count = lambda: 2
def run():
    reporter = RunReporter("test", root / "logs", "logs", verbose=False)
    with reporter.stage("c-analysis"):
        userspace_c.run_userspace_analysis(root / "output", ["a.c", "b.c"])
run_entrypoint(run)
"""
    process = subprocess.Popen(
        [sys.executable, "-B", "-c", entrypoint],
        cwd=ROOT,
        env=environment,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        start_new_session=True,
    )
    try:
        deadline = time.monotonic() + 10
        while not all((tmp_path / source).exists() for source in ("a.c", "b.c")):
            assert process.poll() is None
            assert time.monotonic() < deadline
            time.sleep(0.01)
        process.send_signal(signal.SIGINT)
        assert process.wait(timeout=10) == 130
    finally:
        if process.poll() is None:
            process.send_signal(signal.SIGINT)
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
                process.wait()

    log = (tmp_path / "logs/01-c-analysis.log").read_text(encoding="utf-8")
    for source in ("a.c", "b.c"):
        assert f"stdout {source}\n" in log
        assert f"stderr {source}\n" in log
        assert f" {source} -o " in log
