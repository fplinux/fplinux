# SPDX-License-Identifier: GPL-2.0-only
"""Private runtime logging and action progress."""

from __future__ import annotations

import json
import os
import re
import sys
import time
from contextlib import contextmanager, redirect_stderr, redirect_stdout
from dataclasses import dataclass
from datetime import UTC, datetime
from typing import TYPE_CHECKING

from fplinux_cli.common import replace_file_atomically

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator
    from pathlib import Path
    from typing import TextIO


class LoaderTimeout(SystemExit):
    """A loader stage exhausted its deadline and exited with a diagnostic."""


@dataclass(frozen=True)
class Progress:
    """One observed action stage; counts, when present, are measured bytes."""

    operation: str
    stage: str
    state: str
    scope: str = "step"
    cause: str | None = None
    completed: int | None = None
    total: int | None = None
    exit_status: int | None = None

    def __post_init__(self) -> None:
        """Reject diagnostics and incomplete or inconsistent byte measurements."""
        for value in (self.operation, self.stage, self.state, self.cause):
            if value is not None and re.fullmatch(r"[a-z][a-z0-9-]*", value) is None:
                message = "progress identifiers must be lowercase identifiers"
                raise ValueError(message)
        if self.state not in {"started", "running", "completed", "failed", "cancelled"}:
            message = "invalid progress state"
            raise ValueError(message)
        if self.scope not in {"step", "action"}:
            message = "invalid progress scope"
            raise ValueError(message)
        if self.state == "failed" and self.cause is None:
            message = "a failed stage requires a cause"
            raise ValueError(message)
        if self.cause is not None and self.state not in {"failed", "cancelled"}:
            message = "a cause requires a failed or cancelled state"
            raise ValueError(message)
        if self.exit_status is not None and (
            type(self.exit_status) is not int
            or self.exit_status == 0
            or self.state not in {"failed", "cancelled"}
        ):
            message = "exit status requires a failed or cancelled state"
            raise ValueError(message)
        if (self.completed is None) != (self.total is None):
            message = "both byte counts are required"
            raise ValueError(message)
        if (
            self.completed is not None
            and self.total is not None
            and (
                type(self.completed) is not int
                or type(self.total) is not int
                or not 0 <= self.completed <= self.total
                or self.total == 0
            )
        ):
            message = "invalid byte counts"
            raise ValueError(message)

    def record(self) -> dict[str, str | int]:
        """Return the public fields, without private paths or diagnostics."""
        if self.state in {"failed", "cancelled"}:
            event = "failure"
        elif self.scope == "action" and self.state == "completed":
            event = "action-complete"
        elif self.stage == "loader-complete" and self.state == "completed":
            event = "complete"
        else:
            event = self.stage
        record: dict[str, str | int] = {
            "event": event,
            "operation": self.operation,
            "stage": self.stage,
            "state": self.state,
            "scope": self.scope,
        }
        if self.cause is not None:
            record["cause"] = self.cause
        if self.completed is not None and self.total is not None:
            record.update(completed=self.completed, total=self.total, unit="bytes")
        if self.exit_status is not None:
            record["exit_status"] = self.exit_status
        return record


class RunLog:
    """One private text log and one journal, excluding interactive terminal contents."""

    def __init__(
        self, root: Path, *, protect: Callable[[Path], object], visible: TextIO | None = None
    ) -> None:
        """Create the journal before admitting any bundle content."""
        self.started = datetime.now(UTC)
        self.monotonic = time.monotonic()
        stamp = self.started.strftime("%Y-%m-%d_%H%M%S_%f")
        self.directory = root / stamp
        self.directory.mkdir(mode=0o700)
        protect(self.directory)
        self.path = self.directory / "runtime.log"
        descriptor = os.open(self.path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_APPEND, 0o600)
        self.stream = os.fdopen(descriptor, "w", encoding="utf-8", buffering=1)
        self.visible = sys.stderr if visible is None else visible
        self.stage_started = self.monotonic
        self.stage = "admission"
        self.status = "running"
        self.operation = "run"
        self._write_journal()

    def _write_journal(self, *, finished: datetime | None = None) -> None:
        record = {
            "started_at": self.started.isoformat(),
            "finished_at": finished.isoformat() if finished is not None else None,
            "status": self.status,
            "pid": os.getpid(),
            "parent": None,
            "stages": [{"name": "runtime", "log": self.path.name, "status": self.status}],
            "runtime_stage": self.stage,
        }
        replace_file_atomically(
            self.directory / "run.json", (json.dumps(record) + "\n").encode(), 0o600
        )

    def message(self, text: str) -> None:
        """Show progress and retain the same message with its UTC timestamp."""
        print(text, file=self.visible, flush=True)
        self.record(text)

    def record(self, text: str) -> None:
        """Retain diagnostics without writing to a command's data stream."""
        print(f"{datetime.now(UTC).isoformat()} {text}", file=self.stream, flush=True)

    def progress(self, progress: Progress, *, message: str | None = None) -> None:
        """Record one action stage and optionally show concise human-facing text."""
        if progress.scope == "action" and progress.state in {"failed", "cancelled"}:
            self.status = "failed" if progress.state == "failed" else "interrupted"
        if self.stage != progress.stage:
            now = time.monotonic()
            print(f"Stage {self.stage}: {now - self.stage_started:.2f}s", file=self.stream)
            self.stage, self.stage_started = progress.stage, now
            self._write_journal()
        self.record(json.dumps(progress.record(), separators=(",", ":")))
        if message is not None:
            print(message, file=self.visible, flush=True)
            self.record(message)

    def event(self, stage: str, *, invitation: str) -> None:
        """Record each loader stage without repeating the text log in journal metadata."""
        now = time.monotonic()
        print(f"Stage {self.stage}: {now - self.stage_started:.2f}s", file=self.stream)
        self.stage, self.stage_started = stage, now
        self._write_journal()
        messages = {
            "host-preparation": "Checking the computer and USB access...",
            "network-preparation": "Preparing the phone's USB network connection...",
            "session-preparation": "Creating SSH keys for this boot...",
            "payload-preparation": "Preparing the RAM image...",
            "waiting-for-device": invitation,
            "waiting-for-restart": "Waiting for the preparation system to restart into BootROM...",
            "restart-requested": "The phone scheduled its restart.",
            "device-found": "Phone detected...",
            "ram-loader-start": "Loading the phone into RAM; keep USB connected...",
            "ram-loader-retry": (
                f"Loading the phone into RAM failed. Disconnect USB to retry. {invitation}"
            ),
            "ram-loader-complete": "Phone loaded into RAM.",
            "bootstrap-handoff": "Connecting to the RAM bootstrap...",
            "linux-start": "Starting Linux...",
            "linux-transition": "Waiting for the phone's USB network and SSH...",
            "reader-ready": "The phone-data preparation system is ready.",
            "ssh-ready": "Secure phone connection is ready.",
            "connection-lost": (
                "SSH connection lost. Waiting for the running phone; "
                "reconnect USB if needed. Press Ctrl+C to stop."
            ),
            "session-resumed": "The running phone is connected again.",
            "driver-setup": "Follow the Windows USB driver setup window.",
            "driver-ready": "Phone USB driver is ready.",
            "driver-reconnect": (
                "USB driver installed. Disconnect the phone and power it off; "
                "wait for the next connection prompt."
            ),
            "usb-access-setup": "Setting up USB access; Linux may ask for your password once.",
        }
        if stage in messages:
            self.message(messages[stage])

    @contextmanager
    def capture(self) -> Iterator[TextIO]:
        """Capture backend diagnostics while progress still uses the inherited terminal."""
        with redirect_stdout(self.stream), redirect_stderr(self.stream):
            yield self.stream

    def close(self, status: str) -> None:
        """Publish the final result before releasing the launch lock."""
        if self.status not in {"failed", "interrupted"} or status != "success":
            self.status = status
        print(f"Launch ended after {time.monotonic() - self.monotonic:.2f}s", file=self.stream)
        self._write_journal(finished=datetime.now(UTC))
        self.stream.close()
