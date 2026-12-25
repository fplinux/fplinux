# SPDX-License-Identifier: GPL-2.0-only
"""Prepare the INOI 244 stock CP/AP images for the mocord host process.

The mocord userspace host maps the phone's own MOCOR CP image at its stock
runtime addresses, so it needs the CP payload, the decompressed CP initialised
RW data, the low-RAM vector image, the AP payload, the fixed-NV record stream
and the verified hook address table.  The stock partition payloads are read
from one admitted NAND backup and checked structurally before publishing; the
layout constants are documented in ``evidence/mocord-image-prep-2026-12-18.md``.
"""

from __future__ import annotations

import struct
from typing import TYPE_CHECKING

from fplinux_cli.device_data.formats import PreparedGroup, RequiredPartition
from platforms.ums9117.host.device_data.running_nv import read_running_nv_records

if TYPE_CHECKING:
    from fplinux_cli.device_data.formats import PhysicalNand

CP_PARTITION_ID = 0x00000003
AP_PARTITION_ID = 0x00000004
DOWNLOADED_NV_PARTITION_ID = 0x10000001
RUNNING_NV_PARTITION_ID = 0x10000003
RUNNING_NV_VIRTUAL_BLOCKS = 40

REQUIRED_MOCORD_PARTITIONS = {
    CP_PARTITION_ID: RequiredPartition("cp", 0x100),
    AP_PARTITION_ID: RequiredPartition("ap", 0x100),
    DOWNLOADED_NV_PARTITION_ID: RequiredPartition("DownloadedNV", 0x100),
    RUNNING_NV_PARTITION_ID: RequiredPartition("RunningNV", 0x001),
}

CP_BASE = 0x80A06000
RW_BASE = 0x81730000
DESC_BASE = 0x815359D4
DESC_END = 0x81535A74
CP_SIZE = 0xB88090
AP_BASE = 0x88000000
AP_SIZE = 0x85FFC0
AP_PREFIX_SIZE = 0x200
NV_SIZE = 0x100000
IRAM_SIZE = 0x2000

HANDLER_DECOMPRESS = 0x8142779C
HANDLER_MEMCPY = 0x81427800
HANDLER_ZERO = 0x8142781C

# (expected handler, destination, size) for the ten verified CP load records.
EXPECTED_RECORDS = (
    (HANDLER_DECOMPRESS, RW_BASE, 0x61194),
    (HANDLER_MEMCPY, 0x00000000, 0x1744),
    (HANDLER_MEMCPY, 0x00001744, 0xCC),
    (HANDLER_ZERO, 0x80000000, 0x20000),
    (HANDLER_ZERO, 0x80874000, 0x6000),
    (HANDLER_ZERO, 0x8088A000, 0x30000),
    (HANDLER_ZERO, 0x81630000, 0x100000),
    (HANDLER_ZERO, 0x81791194, 0x708534),
    (HANDLER_ZERO, 0x82FE0000, 0x20000),
    (HANDLER_ZERO, 0x00001810, 0x16C),
)

# Confirmed INOI 244 CP hook targets; names must match mocord's impls[] table.
HOOKS = (
    (0x80B2CAE0, "tx_intctl"),
    (0x80B2CB00, "tx_intctl"),
    (0x80B2CB20, "zero"),
    (0x80B2CB40, "zero"),
    (0x80A09EB0, "tx_sysret"),
    (0x810AD7FC, "tx_timer_set"),
    (0x810AD80C, "tick_read"),
    (0x810AC2DC, "sleep"),
    (0x810B2432, "printf"),
    (0x810B1D12, "sprintf"),
    (0x810AF4DC, "tr_0"),
    (0x810AF554, "tr_f"),
    (0x810AF696, "tr_w"),
    (0x810B2598, "tr_d"),
    (0x810AFE4E, "assert"),
    (0x80CA8B64, "os_fatal"),
    (0x810AA2F4, "mem_set"),
    (0x80AB6CEA, "sio_read"),
    (0x810A97D2, "alloc"),
    (0x810A9850, "alloc"),
    (0x810AA0D8, "alloc"),
    (0x810A98EA, "free"),
    (0x810AE346, "free"),
    (0x810AE014, "sci_alloc"),
    (0x810AE220, "sci_alloc"),
    (0x80A3A0D6, "nv_size"),
    (0x80A3A0F8, "nv_read"),
    (0x80A3A17E, "nv_write"),
    # Stock NV init asserts without BML; mapped to the no-op hook.
    (0x80A3AD6A, "nv_init"),
    (0x80A9EB88, "irq_enable"),
    (0x80A9EBEC, "irq_disable"),
    (0x80B46168, "adi_read"),
    (0x80A9EAC2, "adi_read_raw"),
    (0x80B46092, "adi_write"),
    # RTC bus busy wait: complete emulated RTC accesses instead of waiting
    # for the PMIC interrupt handler that never runs under MOCORD_FAKE.
    (0x80B6F628, "rtc_wait"),
    # Stock's ADI controller init re-enables hardware channels and clobbers
    # the controller setup Linux owns; skip it (reads/writes are emulated).
    (0x80B4612E, "zero"),
    # BVD NAND read: skip the NANDC DMA into stock RAM addresses that alias
    # Linux physical RAM in mocord (run-33 ld-musl page-cache corruption).
    (0x80ACD44E, "nand_read"),
    # CP NAND page read wrapper: its NANDC bus-master DMA writes fixed stock
    # RAM addresses (0x81935880...) that alias Linux physical RAM in mocord
    # (run-92 host text corruption).  Serve synthetic zero pages directly.
    (0x80ACD3AA, "nand_page"),
    (0x812F218E, "mux_write"),
    # CP BML reader for the MMI resource partition (AP type-3 sres read).
    (0x80B9C310, "bml_read"),
    # CP Thumb LDO disable 0x80df2bbc: keep vddsdio/vddsdcore (LDO14/31) on
    # while Linux owns the SDHCI controller.
    (0x80DF2BBC, "ldo_off"),
    # AP runtime sub_88014AE6 (Ghidra 0x88014AE6, Thumb-2): FAT MBR manager
    # allocates a mount buffer from the emulated CP partition geometry
    # (0x80C124F1) and asserts in OSA_MemAlloc (run-47/48).  Fail the mount
    # cleanly; its only caller treats 0 as "no filesystem" and SFS degrades
    # without killing the hosted modem.
    (0x88014CE6, "zero"),
    # AP runtime sub_88711A64 (Ghidra 0x88711A64, Thumb-2), SFS FAT format:
    # the descriptor capacity copied from CP is corrupt (0x80C124F1), so the
    # first allocation asserts in OSA_MemAlloc (run-51).  Return the normal
    # nonzero format error (2) without touching the allocator; SFS closes
    # the device and reports the failure.
    (0x88711C64, "format_fail"),
)

MOCORD_HOOK_NAMES = frozenset({
    "isr_reg",
    "irq_enable",
    "irq_disable",
    "zero",
    "trace",
    "printf",
    "sprintf",
    "sleep",
    "assert",
    "irq_off",
    "irq_restore",
    "nv_size",
    "nv_read",
    "nv_write",
    "tr_d",
    "tr_f",
    "tr_0",
    "tr_w",
    "tr_e",
    "tr_r",
    "tx_sysret",
    "tx_intctl",
    "mux_write",
    "dsm_down",
    "dsm_down_chain",
    "mn_alert",
    "mn_can_connect",
    "mem_set",
    "sio_read",
    "tx_timer_set",
    "tick_read",
    "adi_read",
    "adi_read_raw",
    "adi_write",
    "rtc_wait",
    "alloc",
    "sci_alloc",
    "free",
    "os_fatal",
    "nv_init",
    "nand_read",
    "nand_page",
    "bml_read",
    "ldo_off",
    "format_fail",
})


def _dhtb_payload(partition: bytes, *, expected_size: int, label: str) -> bytes:
    """Take one DHTB partition payload after checking its magic and length."""
    if len(partition) < 0x200 or partition[:4] != b"DHTB":
        message = f"{label} partition is not a DHTB image"
        raise ValueError(message)
    declared = struct.unpack_from("<I", partition, 0x30)[0]
    if declared != expected_size:
        message = f"{label} DHTB payload size {declared:#x} differs from {expected_size:#x}"
        raise ValueError(message)
    if 0x200 + declared > len(partition):
        message = f"{label} DHTB payload runs past its partition"
        raise ValueError(message)
    return partition[0x200 : 0x200 + declared]


def _decode_lz(data: bytes, source: int, size: int) -> bytes:
    """Decode the stock CP load record 0 stream as implemented at 0x8142779c."""
    out = bytearray()
    cursor = source

    def read_byte() -> int:
        nonlocal cursor
        if cursor >= len(data):
            message = "compressed CP stream runs past the payload"
            raise ValueError(message)
        value = data[cursor]
        cursor += 1
        return value

    while len(out) < size:
        control = read_byte()
        literals = (control & 3) or read_byte()
        match = (control >> 4) or read_byte()
        if literals < 1:
            message = "invalid compressed CP literal count"
            raise ValueError(message)
        for _ in range(literals - 1):
            out.append(read_byte())
        if match:
            distance = read_byte()
            high = control & 0xC
            distance += (read_byte() << 8) if high == 0xC else high << 6
            if not 0 < distance <= len(out):
                message = f"invalid compressed CP back reference at {len(out):#x}"
                raise ValueError(message)
            for _ in range(match + 2):
                out.append(out[-distance])
        if len(out) > size:
            message = "decompressed CP record exceeds its declared size"
            raise ValueError(message)
    if cursor != 0x8158C875 - CP_BASE:
        message = "compressed CP record ends at an unexpected offset"
        raise ValueError(message)
    return bytes(out)


def _load_records(payload: bytes) -> tuple[tuple[int, int, int, int], ...]:
    """Read and validate the ten CP load descriptor records."""
    start = DESC_BASE - CP_BASE
    end = DESC_END - CP_BASE
    records = tuple(
        struct.unpack_from("<4I", payload, offset) for offset in range(start, end, 16)
    )
    if len(records) != len(EXPECTED_RECORDS):
        message = "CP descriptor table does not hold ten records"
        raise ValueError(message)
    if struct.unpack_from("<I", payload, end)[0] != 0x45:
        message = "CP descriptor table end marker is missing"
        raise ValueError(message)
    for index, (record, expected) in enumerate(
        zip(records, EXPECTED_RECORDS, strict=True)
    ):
        source, destination, size, handler = record
        exp_handler, exp_destination, exp_size = expected
        if (handler, destination, size) != (exp_handler, exp_destination, exp_size):
            message = f"CP load record {index} does not match the verified layout"
            raise ValueError(message)
        if source < CP_BASE or source >= CP_BASE + len(payload):
            message = f"CP load record {index} source is outside the payload"
            raise ValueError(message)
    return records


def _parse_nv(nv: bytes) -> tuple[bytes, dict[int, bytes]]:
    """Parse the sorted fixed-NV record stream read by mocord's nv_item()."""
    if len(nv) != NV_SIZE:
        message = f"DownloadedNV partition is {len(nv):#x} bytes, expected {NV_SIZE:#x}"
        raise ValueError(message)
    if len(nv) < 4:
        message = "NV image is too short"
        raise ValueError(message)
    header = nv[:4]
    cursor = 4
    previous = -1
    records: dict[int, bytes] = {}
    while cursor + 4 <= len(nv):
        identifier, size = struct.unpack_from("<HH", nv, cursor)
        if identifier == 0xFFFF or size == 0xFFFF:
            break
        end = cursor + 4 + ((size + 3) & ~3)
        if end > len(nv):
            message = f"NV record {identifier:#x} runs past the image"
            raise ValueError(message)
        if identifier <= previous:
            message = "NV identifiers are not sorted and unique"
            raise ValueError(message)
        previous = identifier
        records[identifier] = nv[cursor + 4 : cursor + 4 + size]
        cursor = end
    if not records:
        message = "NV image contains no records"
        raise ValueError(message)
    return header, records


def _check_nv(nv: bytes) -> None:
    """Validate the sorted fixed-NV record stream read by mocord's nv_item()."""
    _parse_nv(nv)


def _merge_nv(fixed: bytes, current: dict[int, bytes]) -> bytes:
    """Overlay the indexed current short/long NV records onto fixed NV defaults."""
    header, records = _parse_nv(fixed)
    records.update(current)
    stream = bytearray(header)
    for identifier in sorted(records):
        payload = records[identifier]
        if len(payload) > 0xFFFF - 1:
            message = f"NV record {identifier:#x} is too large"
            raise ValueError(message)
        stream.extend(struct.pack("<HH", identifier, len(payload)))
        stream.extend(payload)
        stream.extend(bytes(-len(payload) % 4))
    stream.extend(b"\xff\xff\xff\xff")
    if len(stream) > NV_SIZE:
        message = "merged NV records do not fit in the mocord NV image"
        raise ValueError(message)
    stream.extend(b"\xff" * (NV_SIZE - len(stream)))
    merged = bytes(stream)
    _check_nv(merged)
    return merged


def _hook_table(payload: bytes) -> str:
    """Validate the confirmed hook table and render mocord's hooks.txt."""
    seen: set[int] = set()
    end = CP_BASE + len(payload)
    ap_end = AP_BASE + AP_PREFIX_SIZE + AP_SIZE
    lines = []
    for address, name in HOOKS:
        if not (CP_BASE <= address < end or AP_BASE <= address < ap_end):
            message = f"hook {name} at {address:#x} is outside CP/AP code"
            raise ValueError(message)
        if address & 1:
            message = f"hook {name} at {address:#x} is not halfword aligned"
            raise ValueError(message)
        if address in seen:
            message = f"duplicate hook address {address:#x}"
            raise ValueError(message)
        if name not in MOCORD_HOOK_NAMES:
            message = f"unknown mocord hook name {name!r}"
            raise ValueError(message)
        seen.add(address)
        lines.append((address, name))
    lines.sort()
    return "".join(f"{address:#010x} {name}\n" for address, name in lines)


def _low_ram(payload: bytes, records: tuple[tuple[int, int, int, int], ...]) -> bytes:
    """Build the stock 0x2000-byte low-RAM vector/entry image."""
    iram = bytearray(IRAM_SIZE)
    for source, destination, size, handler in records[1:3]:
        if handler != HANDLER_MEMCPY or destination + size > IRAM_SIZE:
            message = "unexpected low-RAM copy record"
            raise ValueError(message)
        offset = source - CP_BASE
        iram[destination : destination + size] = payload[offset : offset + size]
    for _source, destination, size, handler in records[3:]:
        if destination < IRAM_SIZE:
            if handler != HANDLER_ZERO or destination + size > IRAM_SIZE:
                message = "unexpected low-RAM zero record"
                raise ValueError(message)
            iram[destination : destination + size] = bytes(size)
    return bytes(iram)


def prepare_mocord(
    nand: PhysicalNand,
    partitions: dict[int, tuple[int, int]],
    *,
    prefix: str,
) -> PreparedGroup:
    """Prepare verified mocord images from CP, AP, fixed NV and current RunningNV."""
    payload = _dhtb_payload(
        nand.partition_bytes(partitions[CP_PARTITION_ID]),
        expected_size=CP_SIZE,
        label="CP",
    )
    user = _dhtb_payload(
        nand.partition_bytes(partitions[AP_PARTITION_ID]),
        expected_size=AP_SIZE,
        label="AP",
    )
    fixed_nv = nand.partition_bytes(partitions[DOWNLOADED_NV_PARTITION_ID])
    _check_nv(fixed_nv)
    current_nv = read_running_nv_records(
        nand,
        partitions[RUNNING_NV_PARTITION_ID],
        virtual_blocks=RUNNING_NV_VIRTUAL_BLOCKS,
    )
    nv = _merge_nv(fixed_nv, current_nv)
    records = _load_records(payload)
    rw = _decode_lz(payload, records[0][0] - CP_BASE, records[0][2])
    iram = _low_ram(payload, records)
    hooks = _hook_table(payload)

    names = {
        "code": f"{prefix}-mocord-code.bin",
        "rw": f"{prefix}-mocord-rw.bin",
        "iram": f"{prefix}-mocord-iram.bin",
        "user": f"{prefix}-mocord-user.bin",
        "nv": f"{prefix}-mocord-nv.bin",
        "hooks": f"{prefix}-mocord-hooks.txt",
    }
    return PreparedGroup(
        originals={
            names["code"]: payload,
            names["user"]: user,
            names["nv"]: fixed_nv,
        },
        prepared={
            names["code"]: payload,
            names["rw"]: rw,
            names["iram"]: iram,
            # Stock AP code runs from runtime 0x88000200 while the CP maps
            # 0x88000000; the 0x200-byte zero prefix lets mocord map the file
            # directly at 0x88000000 with mmap(2).
            names["user"]: bytes(AP_PREFIX_SIZE) + user,
            names["nv"]: nv,
            names["hooks"]: hooks.encode("ascii"),
        },
    )
