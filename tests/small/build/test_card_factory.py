# SPDX-License-Identifier: GPL-2.0-only
"""Check the factory card's two FIT consumers against the same selected data."""

from __future__ import annotations

import hashlib
import json
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.build.__main__ import manual_card_feature_mask
from fplinux_cli.build.device_tree import exact_path_properties
from fplinux_cli.build.storage import card, stage
from fplinux_cli.device_data.inputs import FirmwareInput

from tests.fdt import binary_tree

if TYPE_CHECKING:
    from pathlib import Path


@pytest.mark.parametrize(
    ("audio", "wcn", "fitted_fm", "expected"),
    [
        (True, True, True, 15),
        (True, True, False, 11),
        (False, True, True, 10),
        (True, False, True, 1),
    ],
)
def test_manual_card_features_use_declared_groups_and_fitted_radio(
    tmp_path: Path, *, audio: bool, wcn: bool, fitted_fm: bool, expected: int
) -> None:
    properties = [
        ("compatible", b"fplinux,ums9117-marlin2-radio\0"),
        ("fplinux,bluetooth-start", bytes(4)),
        ("mac-address-name", b"wifi\0"),
    ]
    if fitted_fm:
        properties.append(("fplinux,fm", b""))
    dtb = tmp_path / "board.dtb"
    dtb.write_bytes(binary_tree([], [("radio", properties, [])]))
    groups: dict[str, list[object]] = {"audio-profile": [], "wcn-firmware": []}
    selected: dict[str, tuple[FirmwareInput, ...]] = {}
    if audio:
        selected["audio-profile"] = (FirmwareInput("audio", "audio.bin", b"a", "a" * 64),)
    if wcn:
        selected["wcn-firmware"] = (FirmwareInput("wcn", "wcn.bin", b"w", "b" * 64),)

    mask = manual_card_feature_mask({"device_data": {"groups": groups}}, dtb, selected)

    assert mask == expected


def test_factory_uses_one_personalized_fit_and_keeps_the_template(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    trailer = (
        b"070701"
        + b"00000000" * 4
        + b"00000001"
        + b"00000000" * 6
        + b"0000000b00000000"
        + b"TRAILER!!!\0"
    )
    ramdisk = b"early init" + trailer.ljust(4096, b"\0")
    dtb = binary_tree(
        [],
        [
            (
                "fplinux-session",
                [("fplinux,features", bytes(4)), ("fplinux,boot-purpose", bytes(4))],
                [],
            )
        ],
    )
    template = binary_tree(
        [],
        [
            (
                "images",
                [],
                [
                    (
                        "fdt",
                        [("data", dtb)],
                        [
                            (
                                "hash",
                                [("algo", b"sha256\0"), ("value", hashlib.sha256(dtb).digest())],
                                [],
                            )
                        ],
                    ),
                    (
                        "ramdisk",
                        [("data", ramdisk)],
                        [
                            (
                                "hash",
                                [
                                    ("algo", b"sha256\0"),
                                    ("value", hashlib.sha256(ramdisk).digest()),
                                ],
                                [],
                            )
                        ],
                    ),
                ],
            )
        ],
    )
    original = tmp_path / "release.itb"
    original.write_bytes(template)
    board = tmp_path / "board.dtb"
    board.write_bytes(dtb)
    target_config = {
        "image": {"kind": "ext4-root"},
        "device_data": {"groups": {"wcn-firmware": []}},
    }
    features = manual_card_feature_mask(target_config, board, {})
    assert features == 1
    work = tmp_path / "work"
    work.mkdir()
    rootfs = tmp_path / "rootfs.cpio"
    rootfs.write_bytes(b"rootfs")
    ext4 = tmp_path / "root.ext4"
    image = tmp_path / "FPLINUX.img.xz"
    observed: list[bytes] = []

    def partition(  # noqa: PLR0913 -- match the partition builder boundary.
        target: str,
        spec: dict[str, object],
        source: Path,
        recipe: str,
        output: Path,
        *,
        fit: Path,
        personal_manifest: Path,
        firmware: object,
        feature_mask: int,
    ) -> Path:
        assert (target, spec, source, recipe, output) == (
            "test-phone",
            {"kind": "ext4-root"},
            rootfs,
            "rootfs-recipe",
            work / "rootfs-image",
        )
        assert firmware == {}
        assert feature_mask == 1
        value = fit.read_bytes()
        observed.append(value)
        first, manifest = personal_manifest.read_text().splitlines()
        assert first == "features=1"
        assert json.loads(manifest)["fit_sha256"] == hashlib.sha256(value).hexdigest()
        ext4.write_bytes(b"verified partition")
        return ext4

    def whole_image(
        config: dict[str, object],
        directory: Path,
        filesystem: Path,
        *,
        cold_boot: object,
        fit: Path,
    ) -> Path:
        assert config == target_config
        assert directory == work
        assert filesystem.read_bytes() == b"verified partition"
        assert cold_boot is None
        observed.append(fit.read_bytes())
        image.write_bytes(b"whole card")
        return image

    monkeypatch.setattr(card, "build_partition", partition)
    monkeypatch.setattr(stage, "build_profile_sd_image", whole_image)
    result = card.build_manual_sd_image(
        "test-phone",
        target_config,
        work,
        rootfs,
        "rootfs-recipe",
        fit=original,
        firmware={},
        feature_mask=features,
        cold_boot=None,
    )

    assert result.read_bytes() == b"whole card"
    assert len(observed) == 2
    assert observed[0] == observed[1]
    assert original.read_bytes() == template
    fit_dtb = exact_path_properties(observed[0], "/images/fdt")["/images/fdt"]["data"]
    session = exact_path_properties(fit_dtb, "/fplinux-session")["/fplinux-session"]
    assert session["fplinux,features"] == b"\0\0\0\x01"
    assert session["fplinux,boot-purpose"] == bytes(4)
