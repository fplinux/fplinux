# SPDX-License-Identifier: GPL-2.0-only
"""NAND v1 publication and unsupported SPI identification boundaries."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest
from fplinux_cli.common import replace_file_atomically
from fplinux_cli.device_data import nand_backup
from fplinux_cli.device_data.nand_format import require_spi_dump_geometry
from fplinux_cli.device_data.nand_geometry import NandGeometry
from fplinux_cli.runtime.nand_backup import backup_nand
from fplinux_cli.runtime.nand_report import unsupported_report
from fplinux_cli.runtime.nand_stream import UnsupportedSpiNand, parse_geometry_report

if TYPE_CHECKING:
    from collections.abc import Callable
    from pathlib import Path
    from typing import Any, BinaryIO

GEOMETRY = NandGeometry("a1b1", "FM25LG01B", 4, 2, 1, 1, 6)
READER = {"raw_device": "/dev/ums9117-nand-raw", "acquisition_recipe": "a" * 64}
UNKNOWN = (
    "id_bytes=b015\nchip=unknown\npage_main_bytes=0\noob_bytes=0\n"
    "pages_per_block=0\nblock_count=0\nraw_bytes=0\ngeometry_source=unknown\n"
    "feature_a0=0x00\nfeature_b0=0x10\nfeature_c0=0x00\n"
)


def _save(output: Path, data: bytes) -> None:
    nand_backup.save_backup_bytes(
        output, data, GEOMETRY, target="demo-phone", acquisition_recipe="a" * 64
    )


def _selected(output: Path) -> tuple[Path, bytes]:
    selected = nand_backup.resolve_managed_backup(output)
    assert selected is not None
    raw = selected.read_bytes()
    assert nand_backup.read_backup_record(selected, raw) is not None
    return selected, raw


@pytest.mark.parametrize("failure", ["receipt", "selection", "after-selection"])
def test_interrupted_pair_publication_keeps_a_complete_selected_pair(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, failure: str
) -> None:
    output = tmp_path / "nand.bin"
    _save(output, b"oldold")
    old, _ = _selected(output)
    replace = replace_file_atomically
    sync = nand_backup._sync_directory  # noqa: SLF001 -- inject a directory sync failure.
    root_syncs = 0

    def fail_replace(path: Path, contents: bytes, mode: int, *, sync: bool = True) -> None:
        if (failure == "receipt" and path.name == "nand.bin.json") or (
            failure == "selection" and path.name == "current"
        ):
            message = "injected publication failure"
            raise OSError(message)
        replace(path, contents, mode, sync=sync)

    def fail_sync(path: Path) -> None:
        nonlocal root_syncs
        if path.name == ".nand.bin.pairs":
            root_syncs += 1
            if failure == "after-selection" and root_syncs == 2:
                message = "injected publication failure"
                raise OSError(message)
        sync(path)

    monkeypatch.setattr(nand_backup, "replace_file_atomically", fail_replace)
    monkeypatch.setattr(nand_backup, "_sync_directory", fail_sync)
    with pytest.raises(OSError, match="injected publication failure"):
        _save(output, b"newnew")
    selected, raw = _selected(output)
    if failure == "after-selection":
        assert selected != old
        assert raw == b"newnew"
    else:
        assert selected == old
        assert raw == b"oldold"


def test_completed_pair_replacement_removes_old_managed_pair(tmp_path: Path) -> None:
    output = tmp_path / "nand.bin"
    _save(output, b"oldold")
    old, _ = _selected(output)
    _save(output, b"newnew")
    selected, raw = _selected(output)
    assert selected != old
    assert raw == b"newnew"
    assert not old.exists()


def test_new_pair_supplies_one_admitted_snapshot_without_a_second_file_hash(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """A locked preparation consumes the exact bytes hashed for its new receipt."""
    from pathlib import Path  # noqa: PLC0415 -- instrument only the owned publication file.

    output = tmp_path / "nand.bin"
    reads: list[Path] = []
    original_read = Path.read_bytes

    def capture(path: Path) -> bytes:
        if path.name == ".image":
            reads.append(path)
        return original_read(path)

    def no_second_hash(_path: Path) -> str:
        pytest.fail("the captured bytes must supply the published digest")

    monkeypatch.setattr(Path, "read_bytes", capture)
    monkeypatch.setattr(nand_backup, "sha256_file", no_second_hash)
    snapshots: list[nand_backup.BackupSnapshot] = []
    digest = nand_backup.write_backup(
        output,
        GEOMETRY,
        target="demo-phone",
        acquisition_recipe="a" * 64,
        write_image=lambda stream: stream.write(b"newnew"),
        snapshot=snapshots.append,
    )
    assert len(reads) == 1
    assert len(snapshots) == 1
    assert snapshots[0].raw == b"newnew"
    assert snapshots[0].record.sha256 == digest
    selected = nand_backup.resolve_managed_backup(output)
    assert selected is not None
    assert nand_backup.read_backup_record(selected, snapshots[0].raw) == snapshots[0].record


def test_interruption_after_pointer_rename_preserves_pair_and_next_commit_cleans_leftovers(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    output = tmp_path / "nand.bin"
    _save(output, b"oldold")
    old, _ = _selected(output)
    replace = replace_file_atomically

    def interrupt_after_replace(
        path: Path, contents: bytes, mode: int, *, sync: bool = True
    ) -> None:
        replace(path, contents, mode, sync=sync)
        if path.name == "current":
            raise KeyboardInterrupt

    with monkeypatch.context() as interrupted:
        interrupted.setattr(nand_backup, "replace_file_atomically", interrupt_after_replace)
        with pytest.raises(KeyboardInterrupt):
            _save(output, b"newnew")

    interrupted_pair, raw = _selected(output)
    assert interrupted_pair != old
    assert raw == b"newnew"
    assert old.exists()

    _save(output, b"final!")
    selected, raw = _selected(output)
    assert raw == b"final!"
    assert selected not in (old, interrupted_pair)
    assert not old.exists()
    assert not interrupted_pair.exists()


def test_replacement_preserves_unowned_files_in_pair_directory(tmp_path: Path) -> None:
    output = tmp_path / "nand.bin"
    _save(output, b"oldold")
    old, _ = _selected(output)
    unrelated = old.parent / "notes"
    unrelated.write_text("keep", encoding="utf-8")

    _save(output, b"newnew")

    assert unrelated.read_text(encoding="utf-8") == "keep"
    assert old.read_bytes() == b"oldold"
    assert _selected(output)[1] == b"newnew"


@pytest.mark.parametrize("oob", [64, 128])
def test_spi_baseline_geometry_accepts_supported_page_layouts(oob: int) -> None:
    require_spi_dump_geometry(
        NandGeometry("c881", "example", 2048, oob, 64, 1024, (2048 + oob) * 65536)
    )


@pytest.mark.parametrize(
    ("main", "oob", "pages", "blocks"),
    [(2048, 32, 64, 1024), (1024, 64, 64, 1024), (2048, 128, 32, 1024)],
)
def test_spi_baseline_geometry_rejects_unsupported_layouts(
    main: int, oob: int, pages: int, blocks: int
) -> None:
    geometry = NandGeometry(
        "c881", "example", main, oob, pages, blocks, (main + oob) * pages * blocks
    )
    with pytest.raises(ValueError, match="unsupported NAND geometry"):
        require_spi_dump_geometry(geometry)


class Phone:
    """Controlled remote NAND identification stream."""

    def __init__(self, report: str) -> None:
        """Set the identification report returned by the reader."""
        self.report = report
        self.commands: list[str] = []

    def stream_remote(
        self,
        session: dict[str, Any],
        command: str,
        destination: BinaryIO,
        *,
        timeout: float,
        progress: Callable[[int], None] | None = None,
    ) -> None:
        """Record the reader command and return its identification report."""
        del session, timeout, progress
        self.commands.append(command)
        destination.write(self.report.encode("ascii"))


def test_unknown_spi_is_typed_before_any_page_stream(tmp_path: Path) -> None:
    phone = Phone(UNKNOWN)
    with pytest.raises(UnsupportedSpiNand) as error:
        backup_nand(lambda: (phone, {}), tmp_path / "nand.bin", target="demo-phone", nand=READER)
    assert error.value.id_bytes == "b015"
    assert error.value.features == (0, 16, 0)
    assert len(phone.commands) == 1
    assert not phone.commands[0].startswith("exec dd ")


@pytest.mark.parametrize(
    "report",
    [
        UNKNOWN.replace("id_bytes=b015", "id_bytes=ffff"),
        UNKNOWN.replace("feature_c0=0x00\n", ""),
        UNKNOWN.removesuffix("\n"),
    ],
)
def test_incomplete_or_invalid_identification_is_not_an_unsupported_chip(report: str) -> None:
    with pytest.raises(SystemExit):
        parse_geometry_report(report, target="demo-phone", nand=READER)


def test_public_report_contains_only_allowlisted_fields() -> None:
    report = unsupported_report(
        UnsupportedSpiNand("b015", (0, 16, 0)),
        operation="ram",
        target="nokia-ta1618",
        model="Nokia TA-1618",
        build="1.0.0",
        reader="reader-v1",
    )
    assert report == (
        "FPLinux unsupported NAND report\n"
        "operation: ram\n"
        "target: nokia-ta1618\n"
        "model: Nokia TA-1618\n"
        "build: 1.0.0\n"
        "reader: reader-v1\n"
        "interface: spi\n"
        "id_bytes: b015\n"
        "feature_a0: 0x00\n"
        "feature_b0: 0x10\n"
        "feature_c0: 0x00\n"
        "admission: unsupported by reader table\n"
        "pages_read: no\n"
    )
    with pytest.raises(ValueError, match="invalid NAND report label"):
        unsupported_report(
            UnsupportedSpiNand("b015", (0, 16, 0)),
            operation="ram",
            target="nokia-ta1618",
            model="/home/private",
            build="1.0.0",
            reader="reader-v1",
        )
