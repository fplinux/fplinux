# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic device-data audio profiles scenarios."""

from __future__ import annotations

import struct
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.device_data import audio_profile

from tests.small.device_data.audio_expected import (
    FITTED_INOI_PROCESSING_SECTION,
    FITTED_NOKIA_PROCESSING_SECTION,
    INOI_VIBRATE_TONE_SECTION,
)
from tests.small.device_data.audio_fixtures import (
    inoi_audio_records,
    nokia_audio_records,
)

if TYPE_CHECKING:
    from collections.abc import Callable


def _every_headfree_level(analog: bytes) -> dict[int, bytes]:
    """Replace the analog half of all nine Headfree volume-level words."""
    return {1072 + 68 + 4 * level: analog for level in range(9)}


@pytest.mark.parametrize("level", [0, 1, 2, 3])
def test_integrated_pa_levels_are_packed_per_route(level: int) -> None:
    downloaded, protected = nokia_audio_records()
    for records in (downloaded, protected):
        arm = bytearray(records[426])
        struct.pack_into("<H", arm, 3 * 1072 + 20, 0x22)
        struct.pack_into("<H", arm, 3 * 1072 + 466, 0x0A)
        struct.pack_into("<H", arm, 1072 + 20, 0x32)
        struct.pack_into("<H", arm, 1072 + 466, 0x1A)
        for index in range(9):
            struct.pack_into("<H", arm, 3 * 1072 + 68 + 4 * index, level)
            struct.pack_into("<H", arm, 1072 + 68 + 4 * index, 0x70 | level)
        records[426] = bytes(arm)
    result = audio_profile.prepare_fixed_playback_profile(
        downloaded,
        protected,
        prefix="example",
        machine_compatible=b"example,phone",
        outputs=("headphones", "speaker"),
    )
    payload = result.prepared["example-audio-profile.bin"]
    assert payload[43:45] == bytes((0x0A, level))
    assert payload[54:57] == bytes((0x1A, level, 7))


@pytest.mark.parametrize(("mode", "analog"), [(3, 4), (1, 0x74)])
def test_integrated_pa_rejects_out_of_range_uniform_level(mode: int, analog: int) -> None:
    downloaded, protected = nokia_audio_records()
    for records in (downloaded, protected):
        arm = bytearray(records[426])
        for index in range(9):
            struct.pack_into("<H", arm, mode * 1072 + 68 + 4 * index, analog)
        records[426] = bytes(arm)
    with pytest.raises(ValueError, match="PA gain"):
        audio_profile.prepare_fixed_playback_profile(
            downloaded,
            protected,
            prefix="example",
            machine_compatible=b"example,phone",
            outputs=("headphones", "speaker"),
        )


class HeadsetGainProfileTests:
    """Protect the compact kernel input and admitted fitted playback gains."""

    def test_headphone_only_profile_contains_only_its_gains_and_processing(self) -> None:
        """One admitted record set supplies Headset without admitting unused routes."""
        records, _protected = nokia_audio_records()
        arm = bytearray(records[426])
        struct.pack_into("<H", arm, 20, 0x0012)
        arm[1072:] = bytes(len(arm) - 1072)
        records[426] = bytes(arm)
        eq_sets = bytearray(records[440])
        eq_sets[544:] = b"\xff" * (len(eq_sets) - 544)
        records[440] = bytes(eq_sets)
        originals = records.copy()

        result = audio_profile.prepare_playback_profile(
            records, prefix="example", machine_compatible=b"example,phone", outputs=("headphones",)
        )

        expected = (
            b"FPAUDIO\0example,phone"
            + b"\0" * 11
            + b"\x01"
            + bytes.fromhex("06 47 42 3d 37 32 2c 26 20 1a")
            + FITTED_NOKIA_PROCESSING_SECTION[:241]
        )
        assert result.prepared == {"example-audio-profile.bin": expected}
        assert len(expected) == 284
        assert records == originals
        assert result.originals == {
            "example-nv425.bin": originals[425],
            "example-nv426.bin": originals[426],
            "example-nv440.bin": originals[440],
        }

    @pytest.mark.parametrize("route", [0x22, 0x32], ids=["speaker", "combined"])
    def test_headphone_only_profile_rejects_a_speaker_headset_route(self, route: int) -> None:
        """The board policy cannot reinterpret a fitted speaker route as headphones."""
        records, _protected = nokia_audio_records()
        arm = bytearray(records[426])
        struct.pack_into("<H", arm, 20, route)
        records[426] = bytes(arm)

        with pytest.raises(ValueError, match=r"Headset.*headphone-only"):
            audio_profile.prepare_playback_profile(
                records,
                prefix="example",
                machine_compatible=b"example,phone",
                outputs=("headphones",),
            )

    def test_speaker_only_profile_excludes_unselected_modes(self) -> None:
        """Handsfree is sufficient even when Headset and Headfree are unusable."""
        downloaded, protected = nokia_audio_records()
        for records in (downloaded, protected):
            arm = bytearray(records[426])
            arm[: 3 * 1072] = bytes(3 * 1072)
            records[426] = bytes(arm)
        result = audio_profile.prepare_fixed_playback_profile(
            downloaded,
            protected,
            prefix="example",
            machine_compatible=b"example,phone",
            outputs=("speaker",),
        )
        expected = (
            b"FPAUDIO\0example,phone"
            + b"\0" * 11
            + b"\x02"
            + bytes.fromhex("1a00 38 34 30 2c 28 24 20 1c 1b")
            + FITTED_NOKIA_PROCESSING_SECTION[241:482]
        )
        assert result.prepared == {"example-audio-profile.bin": expected}
        assert len(expected) == 285

    def test_speaker_only_rejects_different_selected_fixed_copies(self) -> None:
        """Both physical copies must agree on the selected Handsfree mode."""
        downloaded, protected = nokia_audio_records()
        arm = bytearray(protected[426])
        arm[3 * 1072 + 70] ^= 1
        protected[426] = bytes(arm)
        with pytest.raises(ValueError, match="Handsfree NV426 differs"):
            audio_profile.prepare_fixed_playback_profile(
                downloaded,
                protected,
                prefix="example",
                machine_compatible=b"example,phone",
                outputs=("speaker",),
            )

    def test_headphone_only_strict_admission_ignores_other_modes(self) -> None:
        """A disagreement in unused Handsfree data cannot reject headphone playback."""
        downloaded, protected = nokia_audio_records()
        for records in (downloaded, protected):
            arm = bytearray(records[426])
            struct.pack_into("<H", arm, 20, 0x12)
            records[426] = bytes(arm)
        arm = bytearray(protected[426])
        arm[3 * 1072 + 70] ^= 1
        protected[426] = bytes(arm)
        result = audio_profile.prepare_fixed_playback_profile(
            downloaded,
            protected,
            prefix="example",
            machine_compatible=b"example,phone",
            outputs=("headphones",),
        )
        assert result.prepared["example-audio-profile.bin"][32] == 1

    def test_output_order_does_not_change_wire_route_order(self) -> None:
        """The route mask is a set; sections always use headphone, speaker, combined order."""
        records, _protected = nokia_audio_records()
        result = audio_profile.prepare_playback_profile(
            records,
            prefix="example",
            machine_compatible=b"nokia,ta-1618",
            outputs=("speaker", "headphones"),
        )
        expected = (
            b"FPAUDIO\0nokia,ta-1618"
            + b"\0" * 11
            + b"\x03"
            + bytes.fromhex("06 47 42 3d 37 32 2c 26 20 1a")
            + bytes.fromhex("1a00 38 34 30 2c 28 24 20 1c 1b")
            + bytes.fromhex("1a00 07 4e 47 3b 35 2f 2a 24 1f 1a")
            + FITTED_NOKIA_PROCESSING_SECTION
        )
        assert result.prepared == {"example-audio-profile.bin": expected}

    @pytest.mark.parametrize("outputs", [(), ("earpiece",), ("speaker", "speaker")])
    def test_invalid_output_selection_is_rejected(self, outputs: tuple[str, ...]) -> None:
        """The emitted mask cannot encode an empty, unknown or repeated route."""
        records, _protected = nokia_audio_records()
        with pytest.raises(ValueError, match="audio-profile outputs"):
            audio_profile.prepare_playback_profile(
                records, prefix="example", machine_compatible=b"example,phone", outputs=outputs
            )

    def test_unselected_eq_and_playback_modes_need_not_agree_between_copies(self) -> None:
        """Two-copy admission compares only the modes and EQ sets used for playback."""
        downloaded, protected = nokia_audio_records()
        arm = bytearray(protected[426])
        arm[2 * 1072 + 70] ^= 1
        protected[426] = bytes(arm)
        eq_sets = bytearray(protected[440])
        eq_sets[14 * 544 + 20] ^= 1
        protected[440] = bytes(eq_sets)

        result = audio_profile.prepare_fixed_playback_profile(
            downloaded,
            protected,
            prefix="example",
            machine_compatible=b"example,phone",
            outputs=("headphones", "speaker"),
        )

        assert result.prepared["example-audio-profile.bin"][66:] == FITTED_NOKIA_PROCESSING_SECTION

    @pytest.mark.parametrize(
        ("mode_offset", "profile_offset"),
        [(0, 34), (3 * 1072, 45), (1072, 57)],
        ids=["headphones", "speaker", "combined"],
    )
    def test_bounded_nonmonotonic_route_gains_keep_their_volume_level_order(
        self, mode_offset: int, profile_offset: int
    ) -> None:
        """Preserve all nine fitted levels without sorting or smoothing the curve."""
        downloaded, protected = nokia_audio_records()
        for records in (downloaded, protected):
            arm = bytearray(records[426])
            for level, gain in enumerate((110, 97, 82, 69, 55, 44, 26, 37, 18)):
                struct.pack_into("<H", arm, mode_offset + 70 + level * 4, gain)
            records[426] = bytes(arm)
        original_downloaded = downloaded.copy()
        original_protected = protected.copy()

        result = audio_profile.prepare_fixed_playback_profile(
            downloaded,
            protected,
            prefix="example",
            machine_compatible=b"example,phone",
            outputs=("headphones", "speaker"),
        )

        profile = result.prepared["example-audio-profile.bin"]
        assert profile[profile_offset : profile_offset + 9] == bytes.fromhex(
            "6e 61 52 45 37 2c 1a 25 12"
        )
        assert result.originals == {
            "example-nv425.bin": original_downloaded[425],
            "example-nv426.bin": original_downloaded[426],
            "example-nv440.bin": original_downloaded[440],
        }
        assert downloaded == original_downloaded
        assert protected == original_protected

    def test_compatible_fills_the_field_with_one_required_terminator(self) -> None:
        """A 23-byte machine compatible remains complete in the compact kernel input."""
        downloaded, protected = nokia_audio_records()

        result = audio_profile.prepare_fixed_playback_profile(
            downloaded,
            protected,
            prefix="example",
            machine_compatible=b"example,123456789012345",
            outputs=("headphones", "speaker"),
        )

        profile = result.prepared["example-audio-profile.bin"]
        assert profile[:32] == b"FPAUDIO\0example,123456789012345\0"

    @pytest.mark.parametrize(
        "compatible", [b"example,1234567890123456", b"example,12345678901234567"]
    )
    def test_compatible_cannot_be_truncated_or_omit_its_terminator(
        self, compatible: bytes
    ) -> None:
        """An overlong identity cannot produce a profile rejected by the kernel reader."""
        downloaded, protected = nokia_audio_records()

        with pytest.raises(ValueError, match="24-byte terminated field"):
            audio_profile.prepare_fixed_playback_profile(
                downloaded,
                protected,
                prefix="example",
                machine_compatible=compatible,
                outputs=("headphones", "speaker"),
            )

    @pytest.mark.parametrize(
        ("prefix", "compatible", "record_factory", "speaker_vibration", "expected", "size"),
        [
            pytest.param(
                "inoi240",
                b"inoi,240-modern-4g",
                inoi_audio_records,
                True,
                (
                    b"FPAUDIO\0"
                    b"inoi,240-modern-4g\0\0\0\0\0\0"
                    b"\x03"
                    b"\x07\x6c\x61\x56\x4b\x41\x37\x2d\x23\x1b"
                    b"\x1a\x00\x39\x35\x31\x2d\x29\x21\x1d\x19\x17"
                    b"\x1a\x00\x07\x4e\x47\x3b\x35\x2f\x2a\x24\x1f\x1a"
                )
                + FITTED_INOI_PROCESSING_SECTION
                + INOI_VIBRATE_TONE_SECTION,
                823,
                id="inoi240",
            ),
            pytest.param(
                "ta1618",
                b"nokia,ta-1618",
                nokia_audio_records,
                False,
                (
                    b"FPAUDIO\0"
                    b"nokia,ta-1618\0\0\0\0\0\0\0\0\0\0\0"
                    b"\x03"
                    b"\x06\x47\x42\x3d\x37\x32\x2c\x26\x20\x1a"
                    b"\x1a\x00\x38\x34\x30\x2c\x28\x24\x20\x1c\x1b"
                    b"\x1a\x00\x07\x4e\x47\x3b\x35\x2f\x2a\x24\x1f\x1a"
                )
                + FITTED_NOKIA_PROCESSING_SECTION,
                789,
                id="ta1618",
            ),
        ],
    )
    # Profile inputs, expected bytes and size are independent parameterized case dimensions.
    def test_fitted_playback_modes_become_each_exact_profile(  # noqa: PLR0913
        self,
        *,
        prefix: str,
        compatible: bytes,
        record_factory: Callable[[], tuple[dict[int, bytes], dict[int, bytes]]],
        speaker_vibration: bool,
        expected: bytes,
        size: int,
    ) -> None:
        """Fitted records and the given flags become the literal compact payload of each size.

        Each case passes machine_compatible and speaker_vibration itself; the target
        parsers that choose these values for a phone are not executed here.
        """
        downloaded, protected = record_factory()
        original_downloaded = downloaded.copy()
        original_protected = protected.copy()

        result = audio_profile.prepare_fixed_playback_profile(
            downloaded,
            protected,
            prefix=prefix,
            machine_compatible=compatible,
            outputs=("headphones", "speaker"),
            speaker_vibration=speaker_vibration,
        )

        assert result.prepared == {f"{prefix}-audio-profile.bin": expected}
        assert len(expected) == size
        assert result.originals == {
            f"{prefix}-nv425.bin": original_downloaded[425],
            f"{prefix}-nv426.bin": original_downloaded[426],
            f"{prefix}-nv440.bin": original_downloaded[440],
        }
        assert downloaded == original_downloaded
        assert protected == original_protected

    def test_speaker_profiles_select_handsfree_and_headfree_by_name_after_reordering(
        self,
    ) -> None:
        """Speaker and processing sections come from named modes, not fixed mode indexes."""
        downloaded, protected = nokia_audio_records()
        for records in (downloaded, protected):
            arm = bytearray(records[426])
            struct.pack_into("<H", arm, 1072 + 466, 0x0006)
            headfree = bytes(arm[1072 : 2 * 1072])
            handsfree = bytes(arm[3 * 1072 : 4 * 1072])
            arm[1072 : 2 * 1072] = handsfree
            arm[3 * 1072 : 4 * 1072] = headfree
            records[426] = bytes(arm)
        original_downloaded = downloaded.copy()
        original_protected = protected.copy()

        result = audio_profile.prepare_fixed_playback_profile(
            downloaded,
            protected,
            prefix="ta1618",
            machine_compatible=b"nokia,ta-1618",
            outputs=("headphones", "speaker"),
        )

        assert result.prepared["ta1618-audio-profile.bin"][43:] == (
            b"\x1a\x00\x38\x34\x30\x2c\x28\x24\x20\x1c\x1b"
            b"\x06\x00\x07\x4e\x47\x3b\x35\x2f\x2a\x24\x1f\x1a" + FITTED_NOKIA_PROCESSING_SECTION
        )
        assert downloaded == original_downloaded
        assert protected == original_protected

    @pytest.mark.parametrize(
        ("offset", "replacement", "change_both", "error"),
        [
            pytest.param(
                3 * 1072 + 466, b"\x1b\x00", False, "Handsfree NV426 differs", id="different-copy"
            ),
            pytest.param(3 * 1072 + 20, b"\x32\x00", True, "speaker-only", id="combined-route"),
            pytest.param(3 * 1072 + 62, b"\x08\x00", True, "expected 9", id="wrong-level-count"),
            pytest.param(3 * 1072 + 68, b"\x01\x00", True, "PA gain", id="analog-gain"),
            pytest.param(
                3 * 1072 + 70, b"\x80\x00", True, "exceeds 127", id="oversized-digital-gain"
            ),
            pytest.param(
                3 * 1072 + 102,
                b"\xff\x00",
                True,
                "exceeds 127",
                id="oversized-final-digital-gain",
            ),
        ],
    )
    def test_speaker_profile_rejects_wrong_route_or_gain_or_disagreeing_copies(
        self, *, offset: int, replacement: bytes, change_both: bool, error: str
    ) -> None:
        """Only matching speaker-only Handsfree calibration can enable its output."""
        downloaded, protected = nokia_audio_records()
        copies = (downloaded, protected) if change_both else (protected,)
        for records in copies:
            arm = bytearray(records[426])
            arm[offset : offset + len(replacement)] = replacement
            records[426] = bytes(arm)
        with pytest.raises(ValueError, match=error):
            audio_profile.prepare_fixed_playback_profile(
                downloaded,
                protected,
                prefix="ta1618",
                machine_compatible=b"nokia,ta-1618",
                outputs=("headphones", "speaker"),
            )

    @pytest.mark.parametrize(
        ("replacements", "change_both", "error"),
        [
            pytest.param(
                {1072 + 466: b"\x1b\x00"}, False, "Headfree NV426 differs", id="different-copy"
            ),
            pytest.param(
                {1072: b"Headphone"}, True, "exactly one Headfree mode", id="absent-mode"
            ),
            pytest.param(
                {4 * 1072: b"Headfree"}, True, "exactly one Headfree mode", id="duplicate-mode"
            ),
            pytest.param(
                {1072 + 20: b"\x22\x00"}, True, "Headfree does not select", id="speaker-only-route"
            ),
            pytest.param(
                {1072 + 62: b"\x08\x00"}, True, "Headfree app 0 has 8", id="wrong-level-count"
            ),
            pytest.param(
                {1072 + 70: b"\x80\x00"},
                True,
                "Headfree digital gain exceeds 127",
                id="oversized-digital-gain",
            ),
            pytest.param(
                {1072 + 102: b"\xff\x00"},
                True,
                "Headfree digital gain exceeds 127",
                id="oversized-final-digital-gain",
            ),
            pytest.param(
                {1072 + 100: b"\x60\x00"},
                True,
                "analog levels 1..9",
                id="one-analog-level-differs",
            ),
            pytest.param(
                _every_headfree_level(b"\x74\x00"), True, "Headfree PA gain", id="invalid-pa-gain"
            ),
            pytest.param(
                _every_headfree_level(b"\x10\x00"),
                True,
                "Headfree headphone PGA",
                id="headphone-pga-1",
            ),
            pytest.param(
                _every_headfree_level(b"\x80\x00"),
                True,
                "Headfree headphone PGA",
                id="headphone-pga-8",
            ),
            pytest.param(
                _every_headfree_level(b"\x70\x01"),
                True,
                "Headfree analog level sets",
                id="bits-above-pga",
            ),
        ],
    )
    def test_combined_profile_rejects_wrong_route_or_gain_or_disagreeing_copies(
        self, *, replacements: dict[int, bytes], change_both: bool, error: str
    ) -> None:
        """Only one matching headphone-and-speaker Headfree calibration can drive both outputs."""
        downloaded, protected = nokia_audio_records()
        copies = (downloaded, protected) if change_both else (protected,)
        for records in copies:
            arm = bytearray(records[426])
            for offset, replacement in replacements.items():
                arm[offset : offset + len(replacement)] = replacement
            records[426] = bytes(arm)
        with pytest.raises(ValueError, match=error):
            audio_profile.prepare_fixed_playback_profile(
                downloaded,
                protected,
                prefix="ta1618",
                machine_compatible=b"nokia,ta-1618",
                outputs=("headphones", "speaker"),
            )

    @pytest.mark.parametrize(
        ("offset", "replacement", "error"),
        [
            pytest.param(62, b"\x08\x00", "expected 9", id="wrong-level-count"),
            pytest.param(68, b"\x06\x00", "PGA levels 1..9 differ", id="different-pga"),
            pytest.param(70, b"\x80\x00", "exceeds 127", id="oversized-digital-gain"),
            pytest.param(102, b"\xff\x00", "exceeds 127", id="oversized-final-digital-gain"),
        ],
    )
    def test_profile_rejects_unsafe_headset_values(
        self, *, offset: int, replacement: bytes, error: str
    ) -> None:
        """A fitted profile is emitted only from matching, bounded Headset data."""
        # Both NV426 copies receive each change, so the copies still agree.
        downloaded, protected = inoi_audio_records()
        for records in (downloaded, protected):
            changed = bytearray(records[426])
            changed[offset : offset + len(replacement)] = replacement
            records[426] = bytes(changed)
        with pytest.raises(ValueError, match=error):
            audio_profile.prepare_fixed_playback_profile(
                downloaded,
                protected,
                prefix="phone",
                machine_compatible=b"vendor,phone",
                outputs=("headphones", "speaker"),
            )

    def test_profile_rejects_out_of_range_headset_pga(self) -> None:
        """Headset PGA must remain within the supported range even when copies agree."""
        downloaded, protected = inoi_audio_records()
        for records in (downloaded, protected):
            arm = bytearray(records[426])
            for level in range(9):
                struct.pack_into("<H", arm, 68 + 4 * level, 8)
            records[426] = bytes(arm)
        with pytest.raises(ValueError, match=r"outside supported range 2..7"):
            audio_profile.prepare_fixed_playback_profile(
                downloaded,
                protected,
                prefix="phone",
                machine_compatible=b"vendor,phone",
                outputs=("headphones", "speaker"),
            )

    @pytest.mark.parametrize(
        ("identifier", "offset", "replacement", "error"),
        [
            pytest.param(426, 68, b"\x06\x00", "Headset NV426 differs", id="headset-pga"),
            pytest.param(426, 70, b"\x6b\x00", "Headset NV426 differs", id="headset-digital-gain"),
            pytest.param(440, 20, b"\x01\x00", "EQ_Headset NV440 differs", id="headset-eq"),
            pytest.param(
                440, 3 * 544 + 22, b"\xab\x00", "EQ_Handsfree NV440 differs", id="handsfree-eq"
            ),
        ],
    )
    def test_profile_rejects_nv_copies_that_disagree_on_carried_values(
        self, *, identifier: int, offset: int, replacement: bytes, error: str
    ) -> None:
        """DownloadedNV and ProtectNV must agree on every value carried into the profile."""
        downloaded, protected = inoi_audio_records()
        changed = bytearray(protected[identifier])
        changed[offset : offset + len(replacement)] = replacement
        protected[identifier] = bytes(changed)
        with pytest.raises(ValueError, match=error):
            audio_profile.prepare_fixed_playback_profile(
                downloaded,
                protected,
                prefix="phone",
                machine_compatible=b"vendor,phone",
                outputs=("headphones", "speaker"),
            )
