# SPDX-License-Identifier: GPL-2.0-only
"""Shared physical NAND formats and target device-data results."""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from itertools import pairwise
from typing import TYPE_CHECKING, Protocol

from .nand_format import PAGE_MAIN_BYTES, PAGES_PER_BLOCK, PHYSICAL_PAGE_COUNT

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator, Mapping

    from .nand_geometry import NandGeometry

VBM_HEADER_PREFIX = b"VBM_BOOT\x02\x01\x00\x00"
VBM_MAGIC = VBM_HEADER_PREFIX[:8]
_VBM_MAX_PARTITIONS = 100
_VBM_HEADER_BYTES = 0x18
_VBM_ENTRY = struct.Struct("<IHHH")


def nv_checksum(data: bytes) -> int:
    """Return the NV format's little-endian one's-complement checksum."""
    total = 0
    for offset in range(0, len(data) - 1, 2):
        total += data[offset] | data[offset + 1] << 8
    if len(data) % 2:
        total += data[-1]
    total = (total & 0xFFFF) + (total >> 16)
    total = (total & 0xFFFF) + (total >> 16)
    return ~total & 0xFFFF


class NandPartitionReader(Protocol):
    """Small read boundary shared by physical NAND and format-only tests."""

    @property
    def block_count(self) -> int:
        """Return the physical NAND capacity in erase blocks."""
        ...

    @property
    def block_main_bytes(self) -> int:
        """Return the main-area capacity of one physical erase block."""
        ...

    @property
    def correction_bits(self) -> int:
        """Return the declared decoder's maximum correctable bits per codeword."""
        ...

    def raw_page_prefixes(self, size: int) -> Iterator[tuple[int, bytes]]:
        """Yield main offsets and uncorrected prefixes for candidate discovery only."""
        ...

    def main_bytes(self, offset: int, size: int) -> bytes:
        """Read main-area bytes before selecting an admissible table or extent."""
        ...

    def partition_bytes(self, extent: tuple[int, int]) -> bytes:
        """Read one main-area extent whose selected blocks are admissible."""
        ...


@dataclass(frozen=True)
class RequiredPartition:
    """A consumer-owned partition name and the attributes it requires."""

    name: str
    attributes: int


@dataclass(frozen=True)
class AudioProfileContext:
    """Selected machine identity and playback topology for device-data preparation."""

    machine_compatible: bytes
    speaker_vibration: bool
    speaker_from_headphones: bool
    headfree_headphones_only: bool
    outputs: tuple[str, ...] = ()


@dataclass(frozen=True)
class _VbmPartition:
    identifier: int
    attributes: int
    first_block: int
    last_block: int


@dataclass(frozen=True)
class PhysicalNand:
    """Main-area reads and factory-marker checks for one physical page geometry."""

    raw: bytes
    page_bytes: int
    main_decoder: Callable[[bytes, int, int, int], bytes] | None = field(
        default=None, repr=False, compare=False
    )
    correction_bits: int = 0
    page_main_bytes: int = field(default=PAGE_MAIN_BYTES, kw_only=True)
    pages_per_block: int = field(default=PAGES_PER_BLOCK, kw_only=True)

    @property
    def block_count(self) -> int:
        """Return the number of complete erase blocks in this physical image."""
        return len(self.raw) // self.page_bytes // self.pages_per_block

    @property
    def block_main_bytes(self) -> int:
        """Return main-area bytes per erase block."""
        return self.page_main_bytes * self.pages_per_block

    @classmethod
    def from_dump(
        cls,
        raw: bytes,
        *,
        page_bytes: int,
        main_decoder: Callable[[bytes, int, int, int], bytes] | None = None,
        correction_bits: int = 0,
        geometry: NandGeometry | None = None,
    ) -> PhysicalNand:
        """Require a complete physical backup before interpreting target partitions."""
        page_main_bytes = PAGE_MAIN_BYTES
        pages_per_block = PAGES_PER_BLOCK
        page_count = PHYSICAL_PAGE_COUNT
        if geometry is not None:
            page_main_bytes = geometry.page_main_bytes
            pages_per_block = geometry.pages_per_block
            page_count = geometry.block_count * pages_per_block
        expected_size = page_count * page_bytes
        if len(raw) != expected_size:
            raise ValueError(
                f"expected a complete {expected_size}-byte physical NAND backup "
                f"({page_main_bytes} main + {page_bytes - page_main_bytes} OOB bytes per page), "
                f"got {len(raw)} bytes"
            )
        return cls(
            raw,
            page_bytes,
            main_decoder,
            correction_bits,
            page_main_bytes=page_main_bytes,
            pages_per_block=pages_per_block,
        )

    def raw_page_prefixes(self, size: int) -> Iterator[tuple[int, bytes]]:
        """Inspect prefixes without decoding unrelated sectors or admitting blocks."""
        for page in range(len(self.raw) // self.page_bytes):
            position = page * self.page_bytes
            yield page * self.page_main_bytes, self.raw[position : position + size]

    def main_bytes(self, offset: int, size: int) -> bytes:
        """Read main-area bytes without including the intervening physical OOB."""
        available = len(self.raw) // self.page_bytes * self.page_main_bytes
        if offset < 0 or size < 0 or offset + size > available:
            message = "partition extent is outside the physical NAND backup"
            raise ValueError(message)
        if self.main_decoder is not None and size:
            return self.main_decoder(self.raw, self.page_bytes, offset, size)
        output = bytearray()
        while size:
            page, column = divmod(offset, self.page_main_bytes)
            count = min(size, self.page_main_bytes - column)
            position = page * self.page_bytes + column
            output.extend(self.raw[position : position + count])
            offset += count
            size -= count
        return bytes(output)

    def require_good_blocks(self, offset: int, size: int) -> None:
        """Reject selected bad-marked blocks instead of guessing BML replacements."""
        block_main_bytes = self.block_main_bytes
        first = offset // block_main_bytes
        last = (offset + size - 1) // block_main_bytes
        for block in range(first, last + 1):
            for page_in_block in (0, 1):
                page = block * self.pages_per_block + page_in_block
                if self.raw[page * self.page_bytes + self.page_main_bytes] != 0xFF:
                    raise ValueError(
                        f"unsupported bad-block mapping: selected NAND block {block} is marked bad"
                    )

    def partition_bytes(self, extent: tuple[int, int]) -> bytes:
        """Read an admitted physical extent only when its factory markers are clean."""
        offset, size = extent
        contents = self.main_bytes(offset, size)
        self.require_good_blocks(offset, size)
        return contents


def _read_vbm_copy(
    nand: NandPartitionReader,
    offset: int,
) -> tuple[int, tuple[_VbmPartition, ...]]:
    header = nand.partition_bytes((offset, _VBM_HEADER_BYTES))
    if len(header) != _VBM_HEADER_BYTES:
        raise ValueError(f"truncated VBM header at {offset:#x}")
    if not header.startswith(VBM_HEADER_PREFIX):
        raise ValueError(f"unsupported or damaged VBM header at {offset:#x}")

    count = struct.unpack_from("<H", header, 0x16)[0]
    count_limit = min(_VBM_MAX_PARTITIONS, nand.block_count)
    if not 0 < count <= count_limit:
        raise ValueError(f"VBM partition count {count} is outside the 1..{count_limit} bound")
    entries_size = count * _VBM_ENTRY.size
    encoded = nand.partition_bytes((offset + _VBM_HEADER_BYTES, entries_size))
    if len(encoded) != entries_size:
        raise ValueError(f"truncated VBM partition table at {offset:#x}")
    entries = tuple(_VbmPartition(*values) for values in _VBM_ENTRY.iter_unpack(encoded))
    return count, entries


def redundant_vbm_partitions(
    nand: NandPartitionReader,
    copy_offsets: tuple[int, int],
    required: Mapping[int, RequiredPartition],
) -> dict[int, tuple[int, int]]:
    """Admit redundant structural VBM tables and their direct physical extents."""
    first_copy = _read_vbm_copy(nand, copy_offsets[0])
    second_copy = _read_vbm_copy(nand, copy_offsets[1])
    if first_copy != second_copy:
        message = "redundant VBM partition tables disagree"
        raise ValueError(message)

    _count, entries = first_copy
    entries_by_id: dict[int, _VbmPartition] = {}
    for entry in entries:
        if entry.identifier in entries_by_id:
            raise ValueError(f"duplicate VBM partition ID {entry.identifier:#010x}")
        block_count = entry.last_block - entry.first_block + 1
        if block_count <= 0:
            raise ValueError(
                f"VBM partition {entry.identifier:#010x} has a zero or reversed extent"
            )
        if entry.first_block >= nand.block_count or entry.last_block >= nand.block_count:
            raise ValueError(
                f"VBM partition {entry.identifier:#010x} is outside the "
                f"{nand.block_count}-block NAND"
            )
        entries_by_id[entry.identifier] = entry

    ordered = sorted(entries, key=lambda entry: entry.first_block)
    for previous, current in pairwise(ordered):
        if current.first_block <= previous.last_block:
            raise ValueError(
                f"VBM partitions {previous.identifier:#010x} and "
                f"{current.identifier:#010x} overlap"
            )

    admitted: dict[int, _VbmPartition] = {}
    for identifier, requirement in required.items():
        required_entry = entries_by_id.get(identifier)
        if required_entry is None:
            raise ValueError(
                f"required VBM partition {requirement.name} ({identifier:#010x}) is missing"
            )
        if required_entry.attributes != requirement.attributes:
            raise ValueError(
                f"required VBM partition {requirement.name} has attributes "
                f"{required_entry.attributes:#x}; expected {requirement.attributes:#x}"
            )
        admitted[identifier] = required_entry

    return {
        entry.identifier: (
            entry.first_block * nand.block_main_bytes,
            (entry.last_block - entry.first_block + 1) * nand.block_main_bytes,
        )
        for entry in admitted.values()
    }


def fixed_nv_records(partition: bytes, required_sizes: Mapping[int, int]) -> dict[int, bytes]:
    """Read selected exact-size records from one complete sorted fixed NV stream."""
    if len(partition) < 8:
        message = "incomplete fixed NV stream"
        raise ValueError(message)
    # The first word is a per-phone generation, not a fixed magic signature.
    cursor = 4
    previous_id = 0
    records: dict[int, bytes] = {}
    while cursor + 4 <= len(partition):
        identifier, length = struct.unpack_from("<HH", partition, cursor)
        cursor += 4
        if identifier == 0xFFFF and length == 0xFFFF:
            for required_id, required_size in required_sizes.items():
                if required_id not in records or len(records[required_id]) != required_size:
                    raise ValueError(
                        f"fixed NV record {required_id} is missing or has the wrong size"
                    )
            return records
        if identifier <= previous_id or identifier == 0xFFFF:
            message = "damaged fixed NV record ordering"
            raise ValueError(message)
        previous_id = identifier
        padded_length = (length + 3) & ~3
        if cursor + padded_length > len(partition):
            message = "truncated fixed NV record"
            raise ValueError(message)
        if identifier in required_sizes:
            records[identifier] = partition[cursor : cursor + length]
        cursor += padded_length
    message = "fixed NV stream has no complete terminator"
    raise ValueError(message)


@dataclass(frozen=True)
class PreparedGroup:
    """Original records, the complete normalized output and review reports for one group.

    Reports describe the extraction for a person; builds never read them.
    """

    originals: dict[str, bytes]
    prepared: dict[str, bytes]
    reports: dict[str, bytes] = field(default_factory=dict)


@dataclass(frozen=True)
class DeviceDataPreparation:
    """All independently declared groups prepared from one admitted source."""

    groups: dict[str, PreparedGroup]
    unavailable: dict[str, str] = field(default_factory=dict)


def prepare_group(
    result: DeviceDataPreparation, name: str, extract: Callable[[], PreparedGroup]
) -> None:
    """Record a data-format rejection without treating tool failures as unavailable data."""
    try:
        result.groups[name] = extract()
    except ValueError as error:
        result.unavailable[name] = str(error)
