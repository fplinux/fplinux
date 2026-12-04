# SPDX-License-Identifier: GPL-2.0-only
"""The physical NAND page stream used by the authenticated reader."""

from __future__ import annotations

import re
import shlex
import tempfile
from pathlib import PurePosixPath
from typing import TYPE_CHECKING, cast

from fplinux_cli.common import fail
from fplinux_cli.device_data.nand_backup import (
    require_backup_destination,
    resolve_managed_backup,
    write_backup,
)
from fplinux_cli.device_data.nand_geometry import (
    GEOMETRY_SIZE_KEYS,
    NandGeometry,
    nand_interface,
    require_consistent_geometry,
    require_declared_geometry,
)

if TYPE_CHECKING:
    from collections.abc import Callable, Mapping
    from pathlib import Path
    from typing import Any, BinaryIO

    from fplinux_cli.device_data.nand_backup import BackupSnapshot

    from .nand_backup import SessionFactory, SshTransport


GEOMETRY_TIMEOUT_SECONDS = 60
BACKUP_TIMEOUT_SECONDS = 15 * 60
_GEOMETRY_REPORT_KEYS = frozenset(
    {
        "id_bytes",
        "chip",
        *GEOMETRY_SIZE_KEYS,
        "geometry_source",
        "feature_a0",
        "feature_b0",
        "feature_c0",
    }
)
_SPI_FEATURE_KEYS = ("feature_a0", "feature_b0", "feature_c0")
_DECIMAL = re.compile(r"[0-9]+")
_SPI_ID = re.compile(r"[0-9a-f]{4}")
_SPI_FEATURE = re.compile(r"0x[0-9a-f]{2}")


class UnsupportedSpiNand(Exception):  # noqa: N818 -- shared exception used by runtime consumers.
    """A completed SPI identification explicitly rejected by the reader's chip table."""

    def __init__(self, id_bytes: str, features: tuple[int, int, int]) -> None:
        """Retain the complete identification for refusal and reporting."""
        self.id_bytes = id_bytes
        self.features = features
        super().__init__(f"Unsupported SPI NAND {id_bytes}")


def parse_geometry_report(report: str, *, target: str, nand: Mapping[str, Any]) -> NandGeometry:
    """Read the reported geometry after admitting the selected interface."""
    if not report.endswith("\n"):
        fail("NAND geometry report is incomplete")
    values: dict[str, str] = {}
    for line in report.splitlines():
        key, separator, value = line.partition("=")
        if not separator or key not in _GEOMETRY_REPORT_KEYS or key in values:
            fail(f"invalid NAND geometry report line: {line!r}")
        values[key] = value
    feature_keys = set(_SPI_FEATURE_KEYS)
    missing = _GEOMETRY_REPORT_KEYS - feature_keys - set(values)
    if missing:
        fail(f"NAND geometry report lacks: {', '.join(sorted(missing))}")
    source = values["geometry_source"]
    features = set(values) & feature_keys
    if source == "parallel" and features:
        fail("parallel NAND geometry report contains SPI features")
    if features and features != feature_keys:
        missing_features = feature_keys - features
        fail(f"NAND geometry report lacks: {', '.join(sorted(missing_features))}")
    if source == "unknown":
        if nand_interface(nand) == "spi" and features == feature_keys:
            if (
                _SPI_ID.fullmatch(values["id_bytes"]) is None
                or any(values["id_bytes"][index : index + 2] in {"00", "ff"} for index in (0, 2))
                or values["chip"] != "unknown"
                or any(values[key] != "0" for key in GEOMETRY_SIZE_KEYS)
                or any(_SPI_FEATURE.fullmatch(values[key]) is None for key in _SPI_FEATURE_KEYS)
            ):
                fail("invalid unsupported SPI NAND identification report")
            raise UnsupportedSpiNand(
                values["id_bytes"],
                (
                    int(values["feature_a0"], 16),
                    int(values["feature_b0"], 16),
                    int(values["feature_c0"], 16),
                ),
            )
        fail(
            f"the running kernel does not identify this NAND chip: "
            f"id_bytes={values['id_bytes']}; raw NAND reads are unavailable"
        )
    if source != "parallel" and not features:
        fail(f"NAND geometry report lacks: {', '.join(_SPI_FEATURE_KEYS)}")
    if source not in {"table", "parallel"}:
        fail(f"NAND geometry report has an invalid geometry_source: {source}")
    interface = "parallel" if source == "parallel" else "spi"
    if interface != nand_interface(nand):
        fail(f"NAND geometry report source {source!r} does not match target {target}")
    for key in GEOMETRY_SIZE_KEYS:
        if _DECIMAL.fullmatch(values[key]) is None:
            fail(f"NAND geometry report has a non-decimal {key}: {values[key]!r}")
    geometry = NandGeometry(
        id_bytes=values["id_bytes"],
        chip=values["chip"],
        page_main_bytes=int(values["page_main_bytes"]),
        oob_bytes=int(values["oob_bytes"]),
        pages_per_block=int(values["pages_per_block"]),
        block_count=int(values["block_count"]),
        raw_bytes=int(values["raw_bytes"]),
    )
    return require_consistent_geometry(geometry, "NAND geometry report")


def read_geometry_report(ssh: SshTransport, session: dict[str, Any], raw_device: str) -> str:
    """Open the raw reader, which identifies the chip, and read the geometry it reports."""
    attribute = f"/sys/class/misc/{PurePosixPath(raw_device).name}/device/geometry"
    command = f"cat {shlex.quote(attribute)} 3<{shlex.quote(raw_device)}"
    with tempfile.TemporaryFile(mode="w+b") as report:
        ssh.stream_remote(
            session,
            command,
            cast("BinaryIO", report),
            timeout=GEOMETRY_TIMEOUT_SECONDS,
        )
        report.seek(0)
        encoded = report.read()
    try:
        return encoded.decode("ascii")
    except UnicodeDecodeError:
        fail("NAND geometry report is not ASCII text")


def stream_nand(  # noqa: PLR0913 -- transport and physical stream inputs are distinct.
    ssh: SshTransport,
    session: dict[str, Any],
    raw_device: str,
    raw_page_bytes: int,
    stream: BinaryIO,
    *,
    timeout: float,
    progress: Callable[[int], None] | None,
) -> None:
    """Read contiguous physical records, including OOB, in complete-page batches."""
    command = f"exec dd if={shlex.quote(raw_device)} bs={30 * raw_page_bytes}"
    if progress is None:
        ssh.stream_remote(session, command, stream, timeout=timeout)
    else:
        ssh.stream_remote(session, command, stream, timeout=timeout, progress=progress)


def acquire_nand(  # noqa: PLR0913 -- acquisition and observed-result callbacks are distinct.
    connect: SessionFactory,
    output: Path,
    *,
    target: str,
    nand: Mapping[str, Any],
    progress: Callable[[int, int], None] | None,
    identified: Callable[[NandGeometry], None] | None,
    snapshot: Callable[[BackupSnapshot], None] | None,
) -> tuple[Path, str, NandGeometry]:
    """Identify and stream the exact physical NAND before selecting its complete receipt."""
    acquisition_recipe = nand["acquisition_recipe"]
    raw_device = nand["raw_device"]
    require_backup_destination(output, acquisition_recipe)
    ssh, session = connect()
    geometry = parse_geometry_report(
        read_geometry_report(ssh, session, raw_device), target=target, nand=nand
    )
    if identified is not None:
        identified(geometry)
    require_declared_geometry(geometry, target=target, nand=nand, source="the phone's NAND")

    def read_progress(completed: int) -> None:
        if progress is not None and completed < geometry.raw_bytes:
            progress(completed, geometry.raw_bytes)

    def read_image(stream: BinaryIO) -> None:
        if progress is not None:
            progress(0, geometry.raw_bytes)
        stream_nand(
            ssh,
            session,
            raw_device,
            geometry.raw_page_bytes,
            stream,
            timeout=BACKUP_TIMEOUT_SECONDS,
            progress=read_progress if progress is not None else None,
        )

    digest = write_backup(
        output,
        geometry,
        target=target,
        acquisition_recipe=acquisition_recipe,
        interface=nand_interface(nand),
        write_image=read_image,
        snapshot=snapshot,
    )
    selected = resolve_managed_backup(output)
    if selected is None:
        fail("NAND backup selection is missing after publication")
    if progress is not None:
        progress(geometry.raw_bytes, geometry.raw_bytes)
    return selected, digest, geometry
