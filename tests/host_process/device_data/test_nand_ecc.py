# SPDX-License-Identifier: GPL-2.0-only
"""Read real NAND projections through a child that replaces only native BCH correction.

Literal child responses establish sector selection, OOB framing and slicing,
not BCH correctness or hardware behavior.
"""

from __future__ import annotations

import importlib.util
import struct
import sys
from functools import partial
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.device_data.formats import (
    DeviceDataPreparation,
    PhysicalNand,
    PreparedGroup,
    RequiredPartition,
    prepare_group,
)
from fplinux_cli.device_data.partitions import discover_partitions

from tests import ROOT
from tests.fixtures.executables import install_python_script

if TYPE_CHECKING:
    from pathlib import Path
    from types import ModuleType


@pytest.fixture(scope="module")
def ecc_module() -> ModuleType:
    """Import the platform decoder normally without replacing its implementation."""
    path = ROOT / "platforms/ums9117/host/nand_ecc.py"
    spec = importlib.util.spec_from_file_location("ums9117_nand_ecc_under_test", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load the platform module: {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


@pytest.fixture
def correction_process(tmp_path: Path) -> Path:
    """Install an exact-response child at the expensive native tool boundary."""
    tools = tmp_path / "host-tools"
    tools.mkdir()
    install_python_script(
        ROOT / "tests/fixtures/nand-ecc/nand_ecc_child.py", tools / "ums9117-nand-ecc"
    )
    return tools


def _child_response(
    tools: Path,
    *,
    records: bytes,
    corrected: bytes,
    exit_status: int = 0,
    diagnostic: str = "",
) -> None:
    """Provide literal protocol bytes and one controlled process result."""
    (tools / "input.bin").write_bytes(records)
    (tools / "output.bin").write_bytes(corrected)
    (tools / "exit-status.txt").write_text(str(exit_status), encoding="ascii")
    (tools / "diagnostic.txt").write_text(diagnostic, encoding="utf-8")


def _raw_page(
    first: bytes,
    second: bytes,
    first_parity: bytes,
    second_parity: bytes,
    *,
    unused_oob: int = 64,
) -> bytes:
    """Build two main sectors and two 32-byte OOB records, followed by unused OOB."""
    return (
        first
        + second
        + b"\xffabc"
        + first_parity
        + b"ignored"
        + b"defg"
        + second_parity
        + b"outside"
        + b"Z" * unused_oob
    )


def _nand(raw: bytes, module: ModuleType, tools: Path) -> PhysicalNand:
    return PhysicalNand(
        raw,
        2176,
        partial(module.decode_main, tool=tools / "ums9117-nand-ecc"),
        module.CORRECTION_BITS,
    )


def test_decoder_executes_the_caller_selected_tool_path(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    tool = correction_process / "selected-corrector"
    (correction_process / "ums9117-nand-ecc").rename(tool)
    raw = _raw_page(b"A" * 1024, b"B" * 1024, b"1" * 21, b"2" * 21)
    _child_response(
        correction_process,
        records=b"A" * 1024 + b"1" * 21,
        corrected=b"a" * 1024,
    )

    assert ecc_module.decode_main(raw, 2176, 0, 4, tool=tool) == b"aaaa"


def test_vbm_discovery_corrects_page_headers_without_decoding_unrelated_sectors(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    """A 12-bit damaged prefix remains discoverable without probing every NAND sector."""
    table = (
        b"VBM_BOOT\x02\x01\x00\x00"
        + bytes(10)
        + b"\x01\x00"
        + struct.pack("<IHHH", 0x10000018, 0x100, 3, 4)
    )
    corrected = table + b"." * (1024 - len(table))
    damaged = bytearray(corrected)
    damaged[0] ^= 0xFF
    damaged[1] ^= 0x0F
    parity = b"1" * 21
    raw_page = _raw_page(bytes(damaged), b"!" * 1024, parity, bytes(21))
    raw = bytearray(b"\xff" * (6 * 64 * 2176))
    for page in (48, 112):
        raw[page * 2176 : (page + 1) * 2176] = raw_page
    _child_response(
        correction_process,
        records=bytes(damaged) + parity,
        corrected=corrected,
    )

    table_result = discover_partitions(
        _nand(bytes(raw), ecc_module, correction_process),
        {0x10000018: RequiredPartition("CM4", 0x100)},
    )

    assert table_result.kind == "VBM"
    assert table_result.extents == {0x10000018: (0x60000, 0x40000)}


def test_sector_crossing_uses_only_main_and_parity_and_returns_the_exact_slice(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    """Metadata and the unused OOB half never enter the child's correction records."""
    first_parity = bytes.fromhex("0102030405060708090a0b0c0d0e0f101112131415")
    second_parity = bytes.fromhex("2122232425262728292a2b2c2d2e2f303132333435")
    raw = _raw_page(b"A" * 1024, b"B" * 1024, first_parity, second_parity)
    _child_response(
        correction_process,
        records=b"A" * 1024 + first_parity + b"B" * 1024 + second_parity,
        corrected=b"a" * 1020 + b"SECT" + b"OR" + b"b" * 1022,
    )
    nand = _nand(raw, ecc_module, correction_process)

    assert nand.main_bytes(1020, 8) == b"SECTORbb"
    assert nand.raw == raw
    assert PhysicalNand(raw, 2176).main_bytes(1020, 8) == b"AAAABBBB"


def test_64_byte_oob_pages_place_their_records_at_the_same_offsets(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    """DS35M1GA 2112-byte pages use the 64-byte OOB start for both parity records."""
    first_parity = bytes.fromhex("0102030405060708090a0b0c0d0e0f101112131415")
    second_parity = bytes.fromhex("2122232425262728292a2b2c2d2e2f303132333435")
    raw = _raw_page(
        b"A" * 1024, b"B" * 1024, first_parity, second_parity, unused_oob=0
    )
    assert len(raw) == 2112
    _child_response(
        correction_process,
        records=b"B" * 1024 + second_parity,
        corrected=b"b" * 100 + b"SECOND" + b"b" * 918,
    )
    nand = PhysicalNand(
        raw,
        2112,
        partial(ecc_module.decode_main, tool=correction_process / "ums9117-nand-ecc"),
        ecc_module.CORRECTION_BITS,
    )

    assert nand.main_bytes(1124, 8) == b"SECONDbb"


def test_unrelated_page_geometry_is_rejected_before_running_the_host_tool(
    ecc_module: ModuleType, tmp_path: Path
) -> None:
    """Neither 2048-byte main-only pages nor other OOB sizes can select BCH12."""
    with pytest.raises(RuntimeError, match="1088-, 2112- or 2176-byte raw pages"):
        ecc_module.decode_main(b"", 2048, 0, 8, tool=tmp_path / "ums9117-nand-ecc")


def test_page_crossing_selects_adjacent_sectors_and_skips_physical_oob(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    """A requested span reaches the next main page without decoding neighboring sectors."""
    raw = _raw_page(b"A" * 1024, b"B" * 1024, b"1" * 21, b"2" * 21) + _raw_page(
        b"C" * 1024, b"D" * 1024, b"3" * 21, b"4" * 21
    )
    _child_response(
        correction_process,
        records=b"B" * 1024 + b"2" * 21 + b"C" * 1024 + b"3" * 21,
        corrected=b"b" * 1020 + b"PAGE" + b"NEXTDATA" + b"c" * 1016,
    )
    nand = _nand(raw, ecc_module, correction_process)

    assert nand.partition_bytes((2044, 12)) == b"PAGENEXTDATA"
    assert nand.raw == raw


def test_compact_pages_keep_erased_sectors_and_remove_native_padding(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    """Correct a span across two 1024-byte main pages with two 512-byte codewords each."""
    erased = b"\xff" * 512
    erased_parity = b"\xff" * 21
    parity = b"P" * 21
    raw = (
        _raw_page(b"A" * 512, erased, b"1" * 21, erased_parity)[:-64]
        + _raw_page(b"B" * 512, b"C" * 512, parity, b"3" * 21)[:-64]
    )
    _child_response(
        correction_process,
        records=b"\xff" * 1024 + erased_parity + b"B" * 512 + bytes(512) + parity,
        corrected=b"\xff" * 1024 + b"fixed" + b"b" * 507 + bytes(512),
    )
    assert ecc_module.decode_main(
        raw, 1088, 1022, 7, tool=correction_process / "ums9117-nand-ecc"
    ) == (b"\xff\xfffixed")


def test_compact_page_rejects_corrections_outside_the_physical_sector(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    parity = b"P" * 21
    raw = _raw_page(b"A" * 512, b"B" * 512, parity, b"2" * 21)[:-64]
    _child_response(
        correction_process,
        records=b"A" * 512 + bytes(512) + parity,
        corrected=b"A" * 512 + b"\x01" + bytes(511),
    )
    with pytest.raises(ValueError, match="codeword padding at 0x0"):
        ecc_module.decode_main(raw, 1088, 0, 4, tool=correction_process / "ums9117-nand-ecc")


def test_read_inside_one_sector_excludes_a_corrupt_sector_on_the_same_page(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    """Unreadable neighboring sectors cannot prevent extracting selected bytes."""
    raw = _raw_page(b"!" * 1024, b"B" * 1024, bytes(21), b"2" * 21)
    _child_response(
        correction_process,
        records=b"B" * 1024 + b"2" * 21,
        corrected=b"b" * 100 + b"selected" + b"b" * 916,
    )

    assert _nand(raw, ecc_module, correction_process).main_bytes(1124, 8) == b"selected"
    with pytest.raises(RuntimeError, match="unexpected BCH record stream"):
        _nand(raw, ecc_module, correction_process).main_bytes(0, 8)


@pytest.mark.parametrize("marker", [2048, 4224], ids=["first-page", "second-page"])
def test_corrected_main_reads_do_not_clear_either_raw_factory_marker(
    marker: int, ecc_module: ModuleType, correction_process: Path
) -> None:
    """Partition admission still uses both factory markers from the physical backup."""
    raw = bytearray(
        _raw_page(b"A" * 1024, b"B" * 1024, b"1" * 21, b"2" * 21)
        + _raw_page(b"C" * 1024, b"D" * 1024, b"3" * 21, b"4" * 21)
    )
    raw[marker] = 0
    original = bytes(raw)
    _child_response(
        correction_process,
        records=b"B" * 1024 + b"2" * 21,
        corrected=b"b" * 100 + b"selected" + b"b" * 916,
    )
    nand = _nand(original, ecc_module, correction_process)

    assert nand.main_bytes(1124, 8) == b"selected"
    with pytest.raises(ValueError, match="selected NAND block 0 is marked bad"):
        nand.partition_bytes((1124, 8))
    assert nand.raw == original
    with pytest.raises(ValueError, match="selected NAND block 0 is marked bad"):
        PhysicalNand(original, 2176).require_good_blocks(1124, 8)


def test_native_rejection_is_reported_with_the_selected_main_offset(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    """An uncorrectable selected codeword stops extraction rather than returning raw bytes."""
    raw = _raw_page(b"A" * 1024, b"B" * 1024, b"1" * 21, b"2" * 21)
    _child_response(
        correction_process,
        records=b"B" * 1024 + b"2" * 21,
        corrected=b"",
        exit_status=3,
        diagnostic="uncorrectable codeword\n",
    )

    with pytest.raises(
        ValueError, match="NAND ECC correction at main offset 0x400: uncorrectable codeword"
    ):
        _nand(raw, ecc_module, correction_process).main_bytes(1124, 8)


def test_short_native_output_cannot_be_returned_as_a_complete_projection(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    """Successful exit alone does not establish that all selected main bytes were returned."""
    raw = _raw_page(b"A" * 1024, b"B" * 1024, b"1" * 21, b"2" * 21)
    _child_response(
        correction_process,
        records=b"B" * 1024 + b"2" * 21,
        corrected=b"b" * 1023,
    )

    with pytest.raises(RuntimeError, match="incomplete main-area projection"):
        _nand(raw, ecc_module, correction_process).main_bytes(1124, 8)


@pytest.mark.parametrize(
    ("status", "diagnostic"),
    [(1, "cannot read or write NAND ECC stream"), (2, "invalid command line")],
)
def test_native_process_failure_is_not_a_media_rejection(
    ecc_module: ModuleType, correction_process: Path, status: int, diagnostic: str
) -> None:
    raw = _raw_page(b"A" * 1024, b"B" * 1024, b"1" * 21, b"2" * 21)
    _child_response(
        correction_process,
        records=b"B" * 1024 + b"2" * 21,
        corrected=b"",
        exit_status=status,
        diagnostic=diagnostic,
    )
    with pytest.raises(RuntimeError, match=diagnostic):
        _nand(raw, ecc_module, correction_process).main_bytes(1124, 8)


@pytest.mark.parametrize("status", [1, 3], ids=["tool-failure", "uncorrectable-media"])
def test_ecc_failure_only_records_unavailable_for_uncorrectable_media(
    ecc_module: ModuleType, correction_process: Path, status: int
) -> None:
    raw = _raw_page(b"A" * 1024, b"B" * 1024, b"1" * 21, b"2" * 21)
    _child_response(
        correction_process,
        records=b"B" * 1024 + b"2" * 21,
        corrected=b"",
        exit_status=status,
        diagnostic="decoder rejected record",
    )
    nand = _nand(raw, ecc_module, correction_process)
    result = DeviceDataPreparation(
        {"audio-profile": PreparedGroup({"audio": b"saved"}, {"audio": b"profile"})}
    )

    def extract_radio() -> PreparedGroup:
        return PreparedGroup({"radio": nand.main_bytes(1124, 8)}, {"radio": b"prepared"})

    if status == 1:
        with pytest.raises(RuntimeError, match="decoder rejected record"):
            prepare_group(result, "bluetooth", extract_radio)
        assert result.unavailable == {}
    else:
        prepare_group(result, "bluetooth", extract_radio)
        assert "decoder rejected record" in result.unavailable["bluetooth"]
    assert set(result.groups) == {"audio-profile"}


def test_windows_executable_name_returns_the_controlled_corrected_slice(
    ecc_module: ModuleType, correction_process: Path
) -> None:
    """Run the delivered Windows-named executable path at the process boundary."""
    tool = correction_process / "ums9117-nand-ecc.exe"
    (correction_process / "ums9117-nand-ecc").rename(tool)
    raw = _raw_page(b"A" * 1024, b"B" * 1024, b"1" * 21, b"2" * 21)
    _child_response(
        correction_process,
        records=b"B" * 1024 + b"2" * 21,
        corrected=b"b" * 100 + b"selected" + b"b" * 916,
    )

    decoder = partial(ecc_module.decode_main, tool=tool)
    assert PhysicalNand(raw, 2176, decoder, ecc_module.CORRECTION_BITS).main_bytes(1124, 8) == (
        b"selected"
    )
