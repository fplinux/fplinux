# SPDX-License-Identifier: GPL-2.0-only
"""Host sdboot admission with real libfdt and stubbed MMC and bootm boundaries."""

from __future__ import annotations

import hashlib
import struct
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

HARNESS = ROOT / "tests/host_tool/ums9117/uboot"
UBOOT = ROOT / "platforms/ums9117/uboot"
SECTOR_BYTES = 512
CARD_SECTORS = 147456


class SdbootFitAdmissionTests:
    """Admit embedded DTBs and hand off their active contents after bootm preparation."""

    @pytest.fixture(scope="class")
    @classmethod
    def executable(cls, tmp_path_factory: pytest.TempPathFactory) -> Iterator[Path]:
        """Link sdboot once with the controlled host boundaries."""
        with c_build_directory(tmp_path_factory, "ums9117_sdboot") as temporary:
            executable = temporary / "sdboot"
            compilation = compile_c(
                executable,
                [
                    "-std=gnu11",
                    "-D_GNU_SOURCE",
                    "-Wall",
                    "-Werror",
                    "-Wno-int-to-pointer-cast",
                    f"-I{HARNESS / 'sdboot-compat'}",
                    f"-I{HARNESS / 'ums9117-sdio-compat'}",
                    f"-I{UBOOT}",
                    f"-I{ROOT / 'platforms/shared/uboot'}",
                    f"-I{ROOT / 'platforms/ums9117/common'}",
                    str(HARNESS / "ums9117-sdboot.c"),
                    str(UBOOT / "ums9117-sdboot.c"),
                    "-l:libfdt.so.1",
                    "-lcrypto",
                ],
                name="compile sdboot host consumer",
                check=False,
            )
            assert compilation.returncode == 0, compilation.stdout + compilation.stderr
            yield executable

    @pytest.mark.parametrize("defect", ["none", "bad-magic", "bad-size"])
    def test_embedded_dtb_alignment_and_invalid_payloads(
        self, executable: Path, tmp_path: Path, defect: str
    ) -> None:
        """Accept both FIT alignments; report DTB refusals as BOOTM failures with MMC released."""
        work = tmp_path
        dtb = self.make_dtb(work)
        if defect == "none":
            alignments = set()
            for padding in ("pad", "padding"):
                fit, alignment = self.make_fit(work, dtb, padding)
                alignments.add(alignment)
                self.check_admission(executable, fit, alignment, 0)
            assert (alignments) == ({0, 4})
        else:
            # The stubbed FINDOTHER refuses the bad header, as the pinned U-Boot
            # fit_image_load() does; sdboot itself rejects the size mismatch.
            payload = (
                b"\0\0\0\0" + dtb[4:]
                if defect == "bad-magic"
                else dtb[:4] + struct.pack(">I", len(dtb) + 4) + dtb[8:]
            )
            fit, alignment = self.make_fit(work, payload, "padding")
            self.check_admission(executable, fit, alignment, 4)

    @pytest.mark.parametrize(
        ("mode", "compatible", "status"),
        [
            ("padded-fdt", "fplinux,ums9117-musb-inherited", "okay"),
            ("autonomous", "sprd,ums9117-musb", "okay"),
        ],
    )
    def test_handoff_retains_only_the_selected_boot_properties(
        self, executable: Path, tmp_path: Path, mode: str, compatible: str, status: str
    ) -> None:
        """Keep live USB properties in USB mode and discard them on autonomous boot."""
        self.make_dtb(tmp_path)
        tree = tmp_path / "linux.dtb"
        run_process(
            ["fdtput", "-t", "s", str(tree), "/usb", "compatible", compatible],
            name="select the board USB controller",
            timeout=10,
        )
        for name, value in (("features", "b"), ("boot-purpose", "0")):
            run_process(
                ["fdtput", "-t", "x", str(tree), "/fplinux-session", f"fplinux,{name}", value],
                name=f"personalize {name}",
                timeout=10,
                check=True,
            )
        for name, value, length in (
            ("ssh-client-key", "b2", 68),
            ("session-id", "c3", 32),
            ("usb-session", "d4", 256),
        ):
            run_process(
                [
                    "fdtput",
                    "-t",
                    "bx",
                    str(tree),
                    "/fplinux-session",
                    f"fplinux,{name}",
                    *([value] * length),
                ],
                name=f"personalize {name}",
                timeout=10,
                check=True,
            )
        dtb = tree.read_bytes()
        fit, alignment = self.make_fit(tmp_path, dtb, "padding")
        payload = fit.read_bytes()
        card = self.write_card(tmp_path, {"a": (self.boot_record(payload, 1), payload)})
        self.run_card(
            executable,
            card,
            alignment,
            expected_slot="a",
            handoff=[mode, status],
        )

    @pytest.mark.parametrize(
        ("generation_a", "generation_b", "selected"),
        [
            (None, None, ""),
            (None, 1, "b"),
            (10, 11, "b"),
            (4294967295, 11, "a"),
            (11, 11, ""),
        ],
    )
    def test_boot_records_select_the_highest_unambiguous_generation(
        self,
        executable: Path,
        tmp_path: Path,
        generation_a: int | None,
        generation_b: int | None,
        selected: str,
    ) -> None:
        """Use the highest generation and fail before FIT reads if no unique record exists."""
        fit, alignment = self.make_fit(tmp_path, self.make_dtb(tmp_path), "padding")
        payload = fit.read_bytes()
        slots = {
            slot: (self.boot_record(payload, generation), payload)
            for slot, generation in (("a", generation_a), ("b", generation_b))
            if generation is not None
        }
        card = self.write_card(tmp_path, slots)
        outcome = self.run_card(
            executable,
            card,
            alignment,
            expected_slot=selected,
            failure=0 if selected else 3,
        )
        assert outcome.endswith(f"fit_attempts={selected}")

    @pytest.mark.parametrize(
        ("publication", "selected", "attempts"),
        [
            ("promoted-a", "a", "a"),
            ("promoted-b", "b", "b"),
            ("torn-promotion", "", "b"),
            ("secondary-only", "a", "a"),
            ("identical-copies", "a", "a"),
            ("conflicting-copies", "", ""),
        ],
    )
    def test_redundant_slot_records_preserve_the_previous_pair(
        self, executable: Path, tmp_path: Path, publication: str, selected: str, attempts: str
    ) -> None:
        """Select a complete promotion and retain the older header when promotion is torn."""
        fit, alignment = self.make_fit(tmp_path, self.make_dtb(tmp_path), "padding")
        payload = fit.read_bytes()
        damaged_fit = payload[:-1] + bytes((payload[-1] ^ 1,))
        primary = self.boot_record(payload, 10)
        secondary = self.boot_record(payload, 12)
        active_fit = payload
        if publication == "torn-promotion":
            secondary = secondary[:94] + primary[94:]
            active_fit = damaged_fit
        elif publication == "secondary-only":
            primary = bytes(SECTOR_BYTES)
        elif publication == "identical-copies":
            primary = secondary
        elif publication == "conflicting-copies":
            primary = self.boot_record(damaged_fit, 12)
        promoted_slot, current_slot = ("b", "a") if publication == "promoted-b" else ("a", "b")
        card = self.write_card(
            tmp_path,
            {
                promoted_slot: (primary, payload),
                current_slot: (self.boot_record(payload, 11), active_fit),
            },
            secondary={promoted_slot: secondary},
        )
        outcome = self.run_card(
            executable,
            card,
            alignment,
            expected_slot=selected,
            failure=0 if selected else 3,
        )
        assert outcome.endswith(f"fit_attempts={attempts}")

    @pytest.mark.parametrize(
        "damage", ["torn-record", "record-padding", "generation-overflow", "oversized-record"]
    )
    def test_invalid_newer_record_leaves_older_fit_bootable(
        self, executable: Path, tmp_path: Path, damage: str
    ) -> None:
        """Fall back before touching the FIT addressed by an invalid record."""
        fit, alignment = self.make_fit(tmp_path, self.make_dtb(tmp_path), "padding")
        payload = fit.read_bytes()
        newest = self.boot_record(payload, 11)
        if damage == "torn-record":
            newest = b"FPLBOOT1 0000000012" + newest[19:]
        elif damage == "record-padding":
            newest = newest[:-1] + b"\x80"
        elif damage == "generation-overflow":
            newest = self.boot_record(payload, 4294967296)
        elif damage == "oversized-record":
            newest = self.boot_record(payload, 11, fit_bytes=12582913)

        card = self.write_card(
            tmp_path, {"a": (self.boot_record(payload, 10), payload), "b": (newest, payload)}
        )
        outcome = self.run_card(executable, card, alignment, expected_slot="a")
        assert outcome.endswith("fit_attempts=a")

    @pytest.mark.parametrize("damage", ["fit-digest", "fit-io", "record-io"])
    def test_unreadable_fit_does_not_launch_older_slot(
        self, executable: Path, tmp_path: Path, damage: str
    ) -> None:
        """Do not launch older state after a selected FIT fails validation."""
        fit, alignment = self.make_fit(tmp_path, self.make_dtb(tmp_path), "padding")
        payload = fit.read_bytes()
        newest = payload[:-1] + bytes((payload[-1] ^ 1,)) if damage == "fit-digest" else payload
        card = self.write_card(
            tmp_path,
            {
                "a": (self.boot_record(payload, 10), payload),
                "b": (self.boot_record(payload, 11), newest),
            },
        )
        bad_lba = {"fit-io": "32768", "record-io": "4096"}.get(damage)
        outcome = self.run_card(
            executable,
            card,
            alignment,
            expected_slot="",
            failure=3,
            env={"FPLINUX_TEST_SDBOOT_BAD_LBA": bad_lba} if bad_lba else None,
        )
        attempts = "" if damage == "record-io" else "b"
        assert outcome.endswith(f"fit_attempts={attempts}")

    def test_mmc_retry_rejects_a_replaced_card(self, executable: Path, tmp_path: Path) -> None:
        """Keep the admitted card identity across a controller reinitialization."""
        fit, alignment = self.make_fit(tmp_path, self.make_dtb(tmp_path), "padding")
        payload = fit.read_bytes()
        card = self.write_card(tmp_path, {"a": (self.boot_record(payload, 1), payload)})
        outcome = self.run_card(
            executable,
            card,
            alignment,
            expected_slot="",
            failure=3,
            env={
                "FPLINUX_TEST_SDBOOT_BAD_LBA": "4096",
                "FPLINUX_TEST_SDBOOT_REPLACE_CARD": "1",
            },
        )
        assert outcome.endswith("fit_attempts=")

    @pytest.mark.parametrize(
        "fault", ["sector-size", "old-fat-start", "overrun", "extra-partition"]
    )
    def test_reserved_sectors_require_the_card_layout(
        self, executable: Path, tmp_path: Path, fault: str
    ) -> None:
        """Refuse incompatible sector size or MBR geometry before reading reserved sectors."""
        card = self.write_card(tmp_path, {})
        changes = {
            "old-fat-start": (454, 2048),
            "overrun": (474, 16385),
            "extra-partition": (478, 1),
        }
        if fault in changes:
            offset, value = changes[fault]
            with card.open("r+b") as image:
                image.seek(offset)
                image.write(struct.pack("<I", value))
        outcome = self.run_card(
            executable,
            card,
            -1,
            expected_slot="",
            failure=3,
            env={"FPLINUX_TEST_SDBOOT_SECTOR_BYTES": "4096"} if fault == "sector-size" else None,
        )
        assert "reserved_reads=0" in outcome

    def test_reader_respects_exact_fit_limit(self, executable: Path, tmp_path: Path) -> None:
        """Hash only FIT bytes without copying sector padding past the load limit."""
        fit, alignment = self.make_fit(tmp_path, self.make_dtb(tmp_path), "padding")
        payload = fit.read_bytes()
        assert len(payload) % SECTOR_BYTES != 0
        card = self.write_card(tmp_path, {"a": (self.boot_record(payload, 1), payload)})
        self.run_card(
            executable,
            card,
            alignment,
            expected_slot="a",
            env={"FPLINUX_TEST_SDBOOT_FIT_LIMIT": str(len(payload))},
        )
        outcome = self.run_card(
            executable,
            card,
            -1,
            expected_slot="",
            failure=4,
            env={"FPLINUX_TEST_SDBOOT_FIT_LIMIT": str(len(payload) - 1)},
        )
        assert outcome.endswith("fit_attempts=")

    def test_selected_fit_requires_its_target_configuration(
        self, executable: Path, tmp_path: Path
    ) -> None:
        """A readable FIT selected on the card still needs the board's configuration."""
        fit, alignment = self.make_fit(
            tmp_path, self.make_dtb(tmp_path), "padding", target="inoi-240-modern-4g"
        )
        self.check_admission(executable, fit, alignment, 4)

    @pytest.mark.parametrize("image", ["kernel", "fdt", "ramdisk"])
    def test_selected_fit_requires_each_hash_check(
        self, executable: Path, tmp_path: Path, image: str
    ) -> None:
        """Refuse FIT metadata that asks U-Boot to skip a required hash check."""
        dtb = self.make_dtb(tmp_path)
        fit, _ = self.make_fit(tmp_path, dtb, "padding")
        run_process(
            ["fdtput", "-t", "x", str(fit), f"/images/{image}/hash", "uboot-ignore", "1"],
            name="add a FIT hash skip request",
            timeout=10,
            check=True,
        )
        self.check_admission(executable, fit, fit.read_bytes().index(dtb) % 8, 4)

    def make_dtb(self, work: Path) -> bytes:
        """Compile a standalone DTB using the declared quality-runtime dtc."""
        source = work / "linux.dts"
        source.write_bytes((HARNESS / "fixtures/sdboot/linux.dts").read_bytes())
        output = work / "linux.dtb"
        self.compile_tree(source, output)
        return output.read_bytes()

    def make_fit(
        self, work: Path, dtb: bytes, padding: str, *, target: str = "bq-2830l-tank-connect-max"
    ) -> tuple[Path, int]:
        """Vary a normal FIT string to exercise its two possible data alignments."""
        kernel = bytearray(64)
        struct.pack_into("<III", kernel, 0x24, 0x016F2818, 0, 64)
        (work / "zImage").write_bytes(kernel)
        (work / "kernel.sha256").write_bytes(hashlib.sha256(kernel).digest())
        (work / "linux.dtb").write_bytes(dtb)
        (work / "fdt.sha256").write_bytes(hashlib.sha256(dtb).digest())
        ramdisk = b"early firmware"
        (work / "early-firmware.cpio").write_bytes(ramdisk)
        (work / "ramdisk.sha256").write_bytes(hashlib.sha256(ramdisk).digest())
        source = work / "fit.its"
        template = (HARNESS / "fixtures/sdboot-fit.dts").read_text()
        source.write_text(template.replace("ALIGNMENT", padding).replace("TARGET", target))
        output = work / "FPLINUX.ITB"
        self.compile_tree(source, output)
        alignment = output.read_bytes().index(dtb) % 8
        return output, alignment

    def compile_tree(self, source: Path, output: Path) -> None:
        """Compile fixture bytes without touching project build outputs."""
        run_process(
            ["dtc", "-I", "dts", "-O", "dtb", "-o", str(output), str(source)],
            name="compile sdboot fixture tree",
            timeout=30,
            check=True,
        )

    def check_admission(self, executable: Path, fit: Path, alignment: int, failure: int) -> None:
        """Observe the registered command's final handoff or failure callback."""
        payload = fit.read_bytes()
        card = self.write_card(fit.parent, {"a": (self.boot_record(payload, 1), payload)})
        self.run_card(executable, card, alignment, expected_slot="a", failure=failure)

    @staticmethod
    def boot_record(payload: bytes, generation: int, *, fit_bytes: int | None = None) -> bytes:
        """Produce a fixture from the card wire format and independent SHA-256."""
        size = len(payload) if fit_bytes is None else fit_bytes
        digest = hashlib.sha256(payload).hexdigest()
        body = f"FPLBOOT1 {generation:010d} {size:08d} {digest}\n".encode()
        checksum = hashlib.sha256(body).hexdigest().encode()
        return (body + checksum + b"\n").ljust(SECTOR_BYTES, b"\0")

    @staticmethod
    def write_card(
        work: Path,
        slots: dict[str, tuple[bytes, bytes]],
        *,
        secondary: dict[str, bytes] | None = None,
    ) -> Path:
        """Write the two independently addressed slot regions in a sparse card image."""
        card = work / "system-card.img"
        mbr = bytearray(SECTOR_BYTES)
        struct.pack_into("<B3xB3xII", mbr, 446, 0, 0x0C, 65536, 65536)
        struct.pack_into("<B3xB3xII", mbr, 462, 0, 0x83, 131072, 16384)
        mbr[510:] = b"\x55\xaa"
        slot_offsets = {"a": (2048, 3072, 8192), "b": (4096, 5120, 32768)}
        with card.open("wb") as image:
            image.truncate(CARD_SECTORS * SECTOR_BYTES)
            image.write(mbr)
            for slot, (record, payload) in slots.items():
                record_lba, second_lba, fit_lba = slot_offsets[slot]
                image.seek(record_lba * SECTOR_BYTES)
                image.write(record)
                if secondary is not None and slot in secondary:
                    image.seek(second_lba * SECTOR_BYTES)
                    image.write(secondary[slot])
                image.seek(fit_lba * SECTOR_BYTES)
                image.write(payload)
                image.write(b"\x7a" * (-len(payload) % SECTOR_BYTES))
        return card

    @staticmethod
    def run_card(  # noqa: PLR0913 -- explicit inputs and observations of the command harness.
        executable: Path,
        card: Path,
        alignment: int,
        *,
        expected_slot: str,
        failure: int = 0,
        handoff: list[str] | None = None,
        env: dict[str, str] | None = None,
    ) -> str:
        """Observe the boot handoff, failure stage, and attempted FIT reads."""
        result = run_process(
            [
                str(executable),
                str(card),
                str(alignment),
                str(failure),
                expected_slot,
                *(handoff or []),
            ],
            name="run sdboot host consumer",
            timeout=10,
            env=env or {},
        )
        assert result.returncode == 0, result.stdout + result.stderr
        return result.stdout.splitlines()[-1]
