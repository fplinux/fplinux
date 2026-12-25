# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic device-data preparation scenarios."""

from __future__ import annotations

import importlib.util
import struct

import pytest
from fplinux_cli.common import ROOT
from fplinux_cli.device_data import (
    formats as device_data,
)
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.device_data.lte_calibration import LTE_CALIBRATION_RECORD_SIZES

from platforms.ums9117.host.device_data import fitted as fitted_device_data
from platforms.ums9117.host.device_data.marlin2 import radio_image
from tests.small.device_data.audio_expected import (
    FITTED_HEADFREE_SECTION,
    FITTED_INOI_PROCESSING_SECTION,
    INOI_VIBRATE_TONE_SECTION,
)
from tests.small.device_data.audio_fixtures import inoi_audio_records
from tests.small.device_data.cm4_fixtures import cm4_firmware
from tests.small.device_data.mocord_fixtures import (
    mocord_ap_partition,
    mocord_cp_partition,
)
from tests.small.device_data.mocord_fixtures import (
    mocord_ap_partition,
    mocord_cp_partition,
)
from tests.small.device_data.nv_fixtures import (
    empty_remapping_blocks,
    fixed_records,
    indexed_running_nv,
    nv1,
    radio_records,
    running_nv,
)
from tests.small.device_data.partition_fixtures import vbm_table


def itel_running_nv() -> bytearray:
    """Build two current records with redundant indices and one obsolete Wi-Fi address."""
    header = bytes.fromhex("564e5453000008019101a001b0130004100010000101")
    wifi_address = bytes.fromhex("58fe9766a001060001000000021122334455")
    old_address = bytes.fromhex("58fe9755a001060001000000021122334466")
    bluetooth_settings = bytes.fromhex("65fe50889101080001000000") + b"current!"
    index = bytearray(1024)
    index[:16] = bytes.fromhex("f7ee0800001100000000000000000000")
    index[240:256] = bytes.fromhex("f9ed0600001200000000000000000000")
    records = bytearray(b"\xff" * 1024)
    records[256 : 256 + len(bluetooth_settings)] = bluetooth_settings
    records[512 : 512 + len(wifi_address)] = wifi_address
    records[768 : 768 + len(old_address)] = old_address
    block = bytearray(b"\xff" * (64 * 2176))
    # Literal BCH address codewords for logical sectors 0, 2, 3 and 4.
    sectors = (
        ("054f8f000000", header),
        ("05639f010000", index),
        ("855dff010000", index),
        ("0517af020000", records),
    )
    for page, (codeword, main) in enumerate(sectors, start=1):
        start = page * 2176
        block[start : start + len(main)] = main
        tag, parity, remaining = struct.unpack("1s2s3s", bytes.fromhex(codeword))
        block[start + 2049 : start + 2052] = parity + tag
        block[start + 2073 : start + 2076] = remaining
    return block


def itel_external_radio_nand(
    image: bytes, *, conflicting_record: int | None = None
) -> device_data.PhysicalNand:
    """Store fitted audio and WCN without requiring the inactive CM4 partition."""
    downloaded_audio, protected_audio = inoi_audio_records()
    downloaded_records = (
        radio_records() | {401: b"current!", 416: bytes.fromhex("021122334455")} | downloaded_audio
    )
    protected_records = downloaded_records | protected_audio
    if conflicting_record is not None:
        protected_records[conflicting_record] = b"!" + downloaded_records[conflicting_record][1:]
    table = vbm_table(
        (
            (0x10000001, 0x100, 0, 0),
            (0x1000000F, 0x100, 1, 1),
            (0x10000003, 1, 2, 2),
            (0x10000014, 0x100, 3, 7),
        )
    )
    mapping = bytes.fromhex("5f4d41500201000000000000")
    block_bytes = 131072
    payloads = (
        nv1(tuple(sorted(downloaded_records.items()))).ljust(block_bytes, b"\xff"),
        nv1(tuple(sorted(protected_records.items()))).ljust(block_bytes, b"\xff"),
        b"\xff" * block_bytes,
        image.ljust(5 * block_bytes, b"\xff"),
        mapping.ljust(block_bytes, b"\xff") * 2,
        table.ljust(block_bytes, b"\xff") * 2,
    )
    main = b"".join(payloads)
    raw = bytearray(
        b"".join(
            main[offset : offset + 2048] + b"\xff" * 128 for offset in range(0, len(main), 2048)
        )
    )
    block_start = 2 * 64 * 2176
    raw[block_start : block_start + 64 * 2176] = itel_running_nv()
    return device_data.PhysicalNand(bytes(raw), 2176)


def lte_calibration_records() -> dict[int, bytes]:
    """Build one deterministic fixed-NV record for every staged calibration identifier."""
    return {
        identifier: bytes([identifier & 0xFF]) * size
        for identifier, size in LTE_CALIBRATION_RECORD_SIZES.items()
    }


class PartitionPreparationTests:
    """Exercise extraction and copy preservation on synthetic physical pages."""

    @staticmethod
    def _inputs(
        protected_address: bytes = b"A" * 8,
        protected_fm: bytes = bytes(range(128)),
        *,
        oob_bytes: int = 64,
        include_lte_calibration: bool = False,
    ) -> tuple[
        device_data.PhysicalNand,
        dict[int, tuple[int, int]],
    ]:
        original = cm4_firmware()
        downloaded_audio, protected_audio = inoi_audio_records()
        downloaded_records = fixed_records() | {419: bytes(range(128))} | downloaded_audio
        protected_records = {
            401: protected_address,
            402: b"B" * 176,
            404: b"C" * 252,
            419: protected_fm,
        } | protected_audio
        if include_lte_calibration:
            calibration = lte_calibration_records()
            downloaded_records |= calibration
            protected_records |= calibration
        blocks_per_partition = 8 if include_lte_calibration else 1
        partition_size = blocks_per_partition * 131072
        entries = [
            (0x10000018, 0x100, original),
            (0x10000001, 0x100, nv1(tuple(sorted(downloaded_records.items())))),
            (0x1000000F, 0x100, nv1(tuple(sorted(protected_records.items())))),
            (0x10000003, 0x001, running_nv()),
        ]
        if include_lte_calibration:
            entries.extend(
                (
                    (0x00000003, 0x100, mocord_cp_partition()),
                    (0x00000004, 0x100, mocord_ap_partition()),
                    (0x10000006, 0x100, b"GSM DSP\x00"),
                    (0x10000005, 0x100, b"LTE DSP\x00"),
                )
            )
        raw_parts = []
        partitions = {}
        offset = 0
        page_bytes = 2048 + oob_bytes
        for identifier, _attributes, payload in entries:
            if identifier == 0x10000003 and include_lte_calibration:
                size = 48 * 131072
                raw_parts.append(
                    indexed_running_nv(
                        fixed_records(), size_bytes=size, page_bytes=page_bytes
                    )
                )
            else:
                size = max(
                    partition_size,
                    (len(payload) + 131071) // 131072 * 131072,
                )
                main = payload.ljust(size, b"\xff")
                raw_parts.append(
                    b"".join(
                        main[offset : offset + 2048] + b"\xff" * oob_bytes
                        for offset in range(0, len(main), 2048)
                    )
                )
            partitions[identifier] = (offset, size)
            offset += size
        raw = b"".join(raw_parts)
        return device_data.PhysicalNand(raw, page_bytes), partitions

    @staticmethod
    def _with_table(nand: device_data.PhysicalNand) -> device_data.PhysicalNand:
        table = vbm_table(
            (
                (0x10000018, 0x100, 0, 0),
                (0x10000001, 0x100, 1, 1),
                (0x1000000F, 0x100, 2, 2),
                (0x10000003, 1, 3, 3),
            )
        ).ljust(131072, b"\xff")
        oob_bytes = nand.page_bytes - 2048
        table_raw = b"".join(
            table[offset : offset + 2048] + b"\xff" * oob_bytes
            for offset in range(0, len(table), 2048)
        )
        return device_data.PhysicalNand(nand.raw + table_raw * 2, nand.page_bytes)

    @pytest.mark.parametrize(
        ("target", "prefix", "oob_bytes"),
        [
            ("nokia-ta1618", "ta1618", 64),
            ("nokia-110-4g", "nokia110", 64),
            ("inoi-240-modern-4g", "inoi240", 64),
            ("inoi-244-modern-4g", "inoi244", 64),
            ("inoi-244-modern-4g", "inoi244", 128),
            ("maxvi-k15n-4g", "maxvi-k15n-4g", 64),
        ],
    )
    def test_fitted_preparation_uses_the_declared_prefix_and_discovers_partitions(
        self, target: str, prefix: str, oob_bytes: int
    ) -> None:
        """Target partition discovery retains the selected profile identity and topology."""
        include_lte_calibration = target == "inoi-244-modern-4g"
        nand, partitions = self._inputs(
            oob_bytes=oob_bytes, include_lte_calibration=include_lte_calibration
        )
        table = vbm_table(
            tuple(
                (
                    identifier,
                    0x001 if identifier == 0x10000003 else 0x100,
                    offset // 131072,
                    (offset + size) // 131072 - 1,
                )
                for identifier, (offset, size) in partitions.items()
            )
        ).ljust(131072, b"\xff")
        table_raw = b"".join(
            table[offset : offset + 2048] + b"\xff" * oob_bytes
            for offset in range(0, len(table), 2048)
        )
        raw = nand.raw + table_raw * 2
        if include_lte_calibration:
            raw += empty_remapping_blocks(page_bytes=2048 + oob_bytes)
        nand = device_data.PhysicalNand(raw, 2048 + oob_bytes)
        fitted_prefix = load_target(target)["device_data"]["fitted_prefix"]
        audio = device_data.AudioProfileContext(
            machine_compatible=b"example,phone",
            outputs=("headphones", "speaker"),
            speaker_vibration=False,
            speaker_from_headphones=False,
            headfree_headphones_only=False,
        )

        result = fitted_device_data.prepare_fitted_data(nand, audio=audio, prefix=fitted_prefix)

        profile = result.groups["audio-profile"].prepared[f"{prefix}-audio-profile.bin"]
        assert profile[:32] == b"FPAUDIO\0example,phone" + b"\0" * 11
        assert profile[54:] == FITTED_HEADFREE_SECTION + FITTED_INOI_PROCESSING_SECTION
        original = cm4_firmware()
        expected_cm4 = (
            original[:0x114] + b"\x08\xe0" + original[0x116:0x130] + b"\x2b\xe0" + original[0x132:]
        )
        assert result.groups["bluetooth"].originals[f"{prefix}-cm4.bin"] == original
        assert result.groups["bluetooth"].prepared[f"{prefix}-cm4.bin"] == expected_cm4

    @pytest.mark.parametrize(
        ("image_byte", "conflicting_record", "error"),
        [
            pytest.param(b"A", None, None, id="first-handset-image"),
            pytest.param(b"B", None, None, id="second-handset-image"),
            pytest.param(b"A", 401, "RunningNV and fixed NV401 disagree", id="bluetooth-conflict"),
            pytest.param(b"A", 416, "RunningNV and fixed NV416 disagree", id="wifi-conflict"),
        ],
    )
    def test_itel_prepares_external_radio_from_the_same_nand(
        self,
        *,
        image_byte: bytes,
        conflicting_record: int | None,
        error: str | None,
    ) -> None:
        """Fitted audio, calibrated radio and current identities use a single handset image."""
        target = "itel-neo-r60-plus"
        parser = load_target(target)["device_data"]["parser"]
        spec = importlib.util.spec_from_file_location(
            "test_itel_device_data", ROOT / "targets" / target / parser
        )
        assert spec is not None
        assert spec.loader is not None
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        image = image_byte * 592896
        nand = itel_external_radio_nand(image, conflicting_record=conflicting_record)
        audio = device_data.AudioProfileContext(
            machine_compatible=b"itel,neo-r60",
            outputs=("headphones", "speaker"),
            speaker_vibration=False,
            speaker_from_headphones=False,
            headfree_headphones_only=False,
        )
        if error is not None:
            result = module.prepare_device_data(nand, audio=audio)
            assert error in result.unavailable["wcn-firmware"]
            assert "audio-profile" in result.groups
            return

        prepared = module.prepare_device_data(nand, audio=audio).groups

        assert set(prepared) == {"audio-profile", "wcn-firmware"}
        profile = prepared["audio-profile"].prepared["itel-neo-r60-plus-audio-profile.bin"]
        assert profile[:32] == b"FPAUDIO\0itel,neo-r60" + b"\0" * 12
        assert profile[54:] == FITTED_HEADFREE_SECTION + FITTED_INOI_PROCESSING_SECTION
        assert prepared["wcn-firmware"].prepared == {
            "itel-neo-r60-plus-wcn.bin": image,
            "itel-neo-r60-plus-wcn-calibration.bin": b"\x02"
            + b"C" * 615
            + b"\x02\x01"
            + b"K" * 3290,
            "itel-neo-r60-plus-wcn-mac.bin": bytes.fromhex("021122334455"),
            "itel-neo-r60-plus-wcn-bluetooth.bin": b"ed configuration tail"
            + b"T" * 55
            + b"curren"
            + b"T" * 134
            + b"\0" * 4,
        }
        assert prepared["wcn-firmware"].originals["itel-neo-r60-plus-wcn.bin"] == image

    @pytest.mark.parametrize("image_byte", [b"A", b"B"])
    def test_bq_extracts_each_handsets_radio_image(
        self, monkeypatch: pytest.MonkeyPatch, image_byte: bytes
    ) -> None:
        """Both original and prepared BQ images retain the selected NAND bytes."""
        path = ROOT / "targets/bq-2830l-tank-connect-max/device-data/bq2830l_device_data.py"
        spec = importlib.util.spec_from_file_location("test_bq_preparation", path)
        assert spec is not None
        assert spec.loader is not None
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        image = image_byte * 592896
        nand = itel_external_radio_nand(image)
        raw = bytearray(nand.raw)
        obsolete_address = 2 * 64 * 2176 + 4 * 2176 + 768
        raw[obsolete_address : obsolete_address + 32] = b"\xff" * 32
        nand = device_data.PhysicalNand(bytes(raw), 2176)
        partitions = {
            0x10000001: (0, 131072),
            0x1000000F: (131072, 131072),
            0x10000003: (262144, 131072),
            0x10000014: (393216, 655360),
        }
        monkeypatch.setattr(module, "redundant_vbm_partitions", lambda *_args: partitions)
        audio = device_data.AudioProfileContext(
            machine_compatible=b"bq,2830l",
            outputs=("headphones", "speaker"),
            speaker_vibration=False,
            speaker_from_headphones=False,
            headfree_headphones_only=False,
        )

        radio = module.prepare_device_data(nand, audio=audio).groups["wcn-firmware"]

        assert radio.originals["bq-2830l-tank-connect-max-wcn.bin"] == image
        assert radio.prepared["bq-2830l-tank-connect-max-wcn.bin"] == image
        assert radio.prepared["bq-2830l-tank-connect-max-wcn-mac.bin"] == bytes.fromhex(
            "021122334455"
        )

    def test_radio_image_rejects_truncated_extent_and_backup(self) -> None:
        """A too-small partition or unavailable backing bytes cannot yield an image."""
        nand = device_data.PhysicalNand(b"\xff" * (2176 * 64), 2176)
        with pytest.raises(ValueError, match="external radio partition is too small"):
            radio_image(nand, (0, 592895))
        with pytest.raises(ValueError, match="outside the physical NAND backup"):
            radio_image(nand, (0, 592896))

    def test_shared_fitted_extraction_includes_fm_and_rejects_conflicting_copies(self) -> None:
        """Every fitted target needs the same admitted FM group from matching NV419 copies."""
        nand, _ = self._inputs()

        result = fitted_device_data.prepare_fitted_data(
            self._with_table(nand),
            prefix="phone",
            audio=device_data.AudioProfileContext(
                machine_compatible=b"vendor,phone",
                outputs=("headphones", "speaker"),
                speaker_vibration=False,
                speaker_from_headphones=False,
                headfree_headphones_only=False,
            ),
        )

        assert (set(result.groups)) == ({"bluetooth", "audio-profile", "fm-radio"})
        assert (result.groups["fm-radio"].originals) == ({"phone-nv419.bin": bytes(range(128))})
        assert (result.groups["fm-radio"].prepared["phone-fm-config.bin"][:18]) == (
            bytes.fromhex("00 00 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 0e 0f")
        )

        conflicting = bytes(range(127)) + b"\0"
        nand, _ = self._inputs(protected_fm=conflicting)
        result = fitted_device_data.prepare_fitted_data(
            self._with_table(nand),
            prefix="phone",
            audio=device_data.AudioProfileContext(
                machine_compatible=b"vendor,phone",
                outputs=("headphones", "speaker"),
                speaker_vibration=False,
                speaker_from_headphones=False,
                headfree_headphones_only=False,
            ),
        )
        assert "NV419 differs" in result.unavailable["fm-radio"]
        assert set(result.groups) == {"audio-profile", "bluetooth"}

    @pytest.mark.parametrize(
        ("speaker_vibration", "expected_tail"),
        [
            pytest.param(False, b"", id="without-vibration"),
            pytest.param(True, INOI_VIBRATE_TONE_SECTION, id="with-vibration"),
        ],
    )
    def test_speaker_vibration_target_receives_the_vibrate_tone_section(
        self, *, speaker_vibration: bool, expected_tail: bytes
    ) -> None:
        """Partition preparation forwards speaker_vibration; only True appends the tone section."""
        nand, _ = self._inputs()

        result = fitted_device_data.prepare_fitted_data(
            self._with_table(nand),
            prefix="phone",
            audio=device_data.AudioProfileContext(
                machine_compatible=b"vendor,phone",
                outputs=("headphones", "speaker"),
                speaker_vibration=speaker_vibration,
                speaker_from_headphones=False,
                headfree_headphones_only=False,
            ),
        )

        profile = result.groups["audio-profile"].prepared["phone-audio-profile.bin"]
        assert profile[54:] == (
            FITTED_HEADFREE_SECTION + FITTED_INOI_PROCESSING_SECTION + expected_tail
        )

    def test_complete_set_keeps_original_image_and_individual_nv_bytes(self) -> None:
        """Only the prepared CM4 changes; every original remains byte-exact."""
        nand, _ = self._inputs()
        original = cm4_firmware()
        expected_cm4 = (
            original[:0x114] + b"\x08\xe0" + original[0x116:0x130] + b"\x2b\xe0" + original[0x132:]
        )
        expected_originals = {
            "example-cm4.bin": original,
            "example-bt-config.bin": b"A" * 8,
            "example-bt-sprd.bin": b"B" * 176,
            "example-bt-rf-config.bin": b"C" * 252,
        }

        result = fitted_device_data.prepare_fitted_data(
            self._with_table(nand),
            prefix="example",
            audio=device_data.AudioProfileContext(
                machine_compatible=b"vendor,phone",
                outputs=("headphones", "speaker"),
                speaker_vibration=False,
                speaker_from_headphones=False,
                headfree_headphones_only=False,
            ),
        ).groups["bluetooth"]

        assert (result.originals) == (expected_originals)
        assert (result.prepared) == (expected_originals | {"example-cm4.bin": expected_cm4})

    def test_conflicting_protected_nv_cannot_produce_a_firmware_set(self) -> None:
        """Disagreeing fixed copies are rejected instead of selecting one address."""
        nand, _ = self._inputs(protected_address=b"D" * 8)

        result = fitted_device_data.prepare_fitted_data(
            self._with_table(nand),
            prefix="example",
            audio=device_data.AudioProfileContext(
                machine_compatible=b"vendor,phone",
                outputs=("headphones", "speaker"),
                speaker_vibration=False,
                speaker_from_headphones=False,
                headfree_headphones_only=False,
            ),
        )
        assert "DownloadedNV and ProtectNV disagree" in result.unavailable["bluetooth"]
        assert set(result.groups) == {"audio-profile", "fm-radio"}
