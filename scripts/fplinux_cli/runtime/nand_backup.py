# SPDX-License-Identifier: GPL-2.0-only
"""Acquire a raw NAND backup over the selected authenticated SSH session."""

from __future__ import annotations

import time
from dataclasses import replace
from typing import TYPE_CHECKING, Protocol

from fplinux_cli.common import fail
from fplinux_cli.device_data.nand_backup import (
    backup_receipt_path,
    current_backup_snapshot,
    resolve_managed_backup,
)

from . import nand_stream

if TYPE_CHECKING:
    from collections.abc import Callable, Mapping
    from pathlib import Path
    from typing import Any, BinaryIO

    from fplinux_cli.device_data.cache import SelectedPreparation
    from fplinux_cli.device_data.nand_backup import BackupSnapshot
    from fplinux_cli.device_data.nand_geometry import NandGeometry
    from fplinux_cli.device_data.prepare import DeviceDataSpec, DeviceDataTools

    from .events import RunLog
    from .phone_data import _PreparationProgress


class SshTransport(Protocol):
    """Authenticated binary-stream operation supplied by the selected bundle."""

    def stream_remote(
        self,
        session: dict[str, Any],
        command: str,
        destination: BinaryIO,
        *,
        timeout: float,
        progress: Callable[[int], None] | None = None,
    ) -> None:
        """Write remote stdout directly into the supplied local file."""


type SessionFactory = Callable[[], tuple[SshTransport, dict[str, Any]]]


def backup_nand(  # noqa: PLR0913 -- acquisition, progress and snapshot owners are distinct.
    connect: SessionFactory,
    output: Path,
    *,
    target: str,
    nand: Mapping[str, Any],
    progress: Callable[[int, int], None] | None = None,
    identified: Callable[[NandGeometry], None] | None = None,
    snapshot: Callable[[BackupSnapshot], None] | None = None,
) -> Path:
    """Acquire one exact session and publish a complete physical NAND image and its receipt."""
    selected, digest, geometry = nand_stream.acquire_nand(
        connect,
        output,
        target=target,
        nand=nand,
        progress=progress,
        identified=identified,
        snapshot=snapshot,
    )
    print(
        f"NAND backup saved: {selected} ({geometry.raw_bytes} bytes, sha256={digest})",
        flush=True,
    )
    print(
        f"NAND geometry saved: {backup_receipt_path(selected)} "
        f"(chip {geometry.chip}, id_bytes {geometry.id_bytes})",
        flush=True,
    )
    return selected


def read_nand_backup(  # noqa: PLR0913 -- NAND output and phone feedback have distinct owners.
    connection: tuple[SshTransport, dict[str, Any]],
    runtime: dict[str, Any],
    data: Path,
    log: RunLog,
    *,
    output: Path | None = None,
    phone_progress: _PreparationProgress | None = None,
    diagnostic: bool = False,
    identified: Callable[[NandGeometry], None] | None = None,
    snapshot: Callable[[BackupSnapshot], None] | None = None,
) -> Path:
    """Read one full NAND stream with matching host and phone progress."""
    from .events import Progress  # noqa: PLC0415

    nand = runtime["nand"]
    if not isinstance(nand, dict) or not isinstance(nand.get("raw_device"), str):
        fail("This bundle does not declare its read-only NAND reader")
    started = time.monotonic()
    last_update = 0.0

    def progress(completed: int, total: int) -> None:
        nonlocal last_update
        now = time.monotonic()
        if completed not in (0, total) and now - last_update < 1:
            return
        last_update = now
        mib = 1024 * 1024
        elapsed = max(now - started, 0.001)
        log.progress(
            Progress(
                log.operation,
                "reading",
                "completed" if completed == total else "running",
                completed=completed,
                total=total,
            ),
            message=(
                f"Reading NAND: {completed / total:6.1%} "
                f"({completed / mib:.1f}/{total / mib:.1f} MiB) "
                f"· {completed / mib / elapsed:.2f} MiB/s"
            ),
        )
        if phone_progress is not None:
            phone_progress.reading(completed, total)

    log.message("Reading the complete NAND backup; keep USB connected. Ctrl+C cancels.")
    log.progress(Progress(log.operation, "identifying", "running"))
    with log.capture():
        backup = backup_nand(
            lambda: connection,
            output or data / "nand.bin",
            target=runtime["target"],
            nand=nand,
            progress=progress,
            identified=identified,
            snapshot=snapshot,
        )
    if diagnostic:
        log.message(f"Backup: {backup}\nReceipt: {backup_receipt_path(backup)}")
    else:
        log.message("NAND backup saved and verified.")
    return backup


class NandSource:
    """The selected platform's physical NAND acquisition and admitted snapshot."""

    supports_unsupported = True

    def __init__(  # noqa: PLR0913 -- source, runtime and reader lifetime inputs are distinct.
        self,
        spec: DeviceDataSpec,
        tools: DeviceDataTools,
        store: Path,
        *,
        data: Path | None,
        runtime: dict[str, Any],
        log: RunLog | None,
    ) -> None:
        """Bind the selected source and optional live reader context."""
        self.spec, self.tools = spec, tools
        self.backup, self.destination = store / "nand.bin", store / "phone"
        self.data, self.runtime, self.log = data, runtime, log
        self.snapshot: BackupSnapshot | None = None

    def current(self) -> bool:
        """Admit the saved NAND pair and retain its bytes."""
        self.snapshot = current_backup_snapshot(
            self.backup, target=self.spec.target, nand=self.runtime["nand"]
        )
        return self.snapshot is not None

    def acquire(
        self,
        connection: tuple[SshTransport, dict[str, Any]],
        progress: _PreparationProgress | None,
        identified: Callable[[str], None],
    ) -> bool:
        """Read and retain a new complete physical NAND pair."""
        if self.data is None or self.log is None:
            fail("NAND acquisition requires an active reader context")

        def retain(snapshot: BackupSnapshot) -> None:
            self.snapshot = snapshot

        read_nand_backup(
            connection,
            self.runtime,
            self.data,
            self.log,
            output=self.backup,
            phone_progress=progress,
            identified=lambda geometry: identified(geometry.id_bytes),
            snapshot=retain,
        )
        if self.snapshot is None:
            fail("The NAND backup did not satisfy the selected reader contract")
        return True

    def verify(
        self,
        connection: tuple[SshTransport, dict[str, Any]],
        identified: Callable[[str], None],
    ) -> None:
        """Match the connected chip to the retained pair before card operations."""
        from .events import Progress  # noqa: PLC0415

        if self.log is None:
            fail("NAND identification requires an active reader context")
        if self.snapshot is None:
            fail("The selected NAND backup is missing")
        self.log.progress(Progress(self.log.operation, "identifying", "running"))
        transport, session = connection
        with self.log.capture():
            observed = nand_stream.parse_geometry_report(
                nand_stream.read_geometry_report(
                    transport, session, self.runtime["nand"]["raw_device"]
                ),
                target=self.spec.target,
                nand=self.runtime["nand"],
            )
        identified(observed.id_bytes)
        expected = self.snapshot.record.geometry
        if replace(observed, chip=expected.chip) != expected:
            fail(
                "The connected NAND geometry differs from the saved backup. "
                "Select the correct handset and phone data with --phone-data PATH."
            )

    def selected(self) -> SelectedPreparation | None:
        """Admit prepared groups against the retained NAND receipt."""
        from fplinux_cli.device_data.cache import selected_preparation  # noqa: PLC0415

        if self.snapshot is None:
            return None
        return selected_preparation(self.spec, self.tools, self.destination, self.snapshot.record)

    def prepare(self) -> None:
        """Prepare groups from the retained physical source."""
        from fplinux_cli.device_data.prepare import prepare_from_nand  # noqa: PLC0415

        backup = resolve_managed_backup(self.backup)
        if backup is None or self.snapshot is None:
            fail("The selected NAND backup is missing")
        prepare_from_nand(
            self.spec,
            backup,
            self.destination,
            self.tools,
            replace=self.destination.exists(),
            snapshot=self.snapshot,
        )
