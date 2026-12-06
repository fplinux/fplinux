# SPDX-License-Identifier: GPL-2.0-only
"""Behavioral checks for named device-data groups in immutable builds."""

from __future__ import annotations

import hashlib
import lzma
import shutil
from dataclasses import dataclass
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.device_data import inputs as firmware_inputs
from fplinux_cli.device_data.formats import AudioProfileContext
from fplinux_cli.device_data.original_files import read_original_files, save_original_files
from fplinux_cli.device_data.prepare import DeviceDataSpec, DeviceDataTools, prepare_from_originals
from fplinux_cli.manifests import values

from tests import ROOT

if TYPE_CHECKING:
    from pathlib import Path


def _declaration(
    source: str,
    destination: str,
    size: int,
    sha256: str | None = None,
) -> dict[str, object]:
    declaration: dict[str, object] = {
        "source": source,
        "destination": destination,
        "size": size,
    }
    if sha256 is not None:
        declaration["sha256"] = sha256
    return declaration


@dataclass(frozen=True)
class FirmwareInputs:
    """Selected phone data and mutable declarations owned by one case."""

    root: Path
    phone: Path
    groups: dict[str, list[dict[str, object]]]
    target: str

    @property
    def spec(self) -> DeviceDataSpec:
        """Describe this case's selected phone data."""
        return DeviceDataSpec(
            target=self.target,
            parser=None,
            originals_parser=ROOT / "tests/fixtures/original-files/firmware_parser.py",
            groups=self.groups,
            audio=AudioProfileContext(
                machine_compatible=b"test,phone",
                speaker_vibration=False,
                speaker_from_headphones=False,
                headfree_headphones_only=False,
            ),
            preparation_recipe="b" * 64,
        )

    def write_group(self, name: str, files: dict[str, bytes], *, root: Path | None = None) -> Path:
        """Publish a new preparation and its matching source and output receipts."""
        store = self.phone.parent if root is None else root
        source = store / "originals"
        manifest = source / "manifest.json"
        originals = read_original_files(self.target, manifest).files if manifest.exists() else {}
        originals = {
            key: value for key, value in originals.items() if not key.startswith(name + "--")
        }
        originals.update({f"{name}--{filename}": data for filename, data in files.items()})
        manifest = save_original_files(self.target, originals, source, acquisition_recipe=None)
        phone = store / "phone"
        prepare_from_originals(
            self.spec, manifest, phone, DeviceDataTools(), replace=phone.exists()
        )
        return phone / "groups" / name

    def capture(
        self, *, root: Path | None = None
    ) -> dict[str, tuple[firmware_inputs.FirmwareInput, ...]]:
        """Capture admitted inputs through the production flat-store consumer."""
        return firmware_inputs.capture_external_device_data(
            self.target,
            self.groups,
            root=root,
            spec=self.spec,
            tools=DeviceDataTools(),
        )


@pytest.fixture
def firmware_generation(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> FirmwareInputs:
    """Own one isolated selected phone store until teardown."""
    monkeypatch.setenv("HOME", str(tmp_path / "home"))
    monkeypatch.setenv("XDG_DATA_HOME", str(tmp_path / "data"))
    monkeypatch.setenv("LOCALAPPDATA", str(tmp_path / "local"))
    target = "demo"
    phone = tmp_path / "data/fplinux/phones/demo/phone"
    phone.parent.mkdir(parents=True)
    groups: dict[str, list[dict[str, object]]] = {
        "bluetooth": [_declaration("controller.bin", "chip/controller.bin", 8)],
        "audio-profile": [_declaration("profile.bin", "fplinux/profile.bin", 7)],
    }
    return FirmwareInputs(tmp_path, phone, groups, target)


class FirmwareInputTests:
    """Keep optional groups, build identity, and their consumers explicit."""

    def test_firmware_schema_preserves_a_safe_record(self) -> None:
        """Each group declaration names one source and one firmware destination."""
        contents = b"firmware"
        digest = hashlib.sha256(contents).hexdigest()
        normalized = values.firmware_array(
            [_declaration("controller.bin", "chip/controller.bin", 8, digest)],
            "target bluetooth firmware",
        )

        assert (normalized) == (
            [
                {
                    "source": "controller.bin",
                    "destination": "chip/controller.bin",
                    "size": 8,
                    "sha256": digest,
                }
            ]
        )

    @pytest.mark.parametrize(
        ("records", "reason"),
        [
            pytest.param(
                [_declaration("private/controller.bin", "chip/controller.bin", 8)],
                "source must be a filename without directories",
                id="source-directory",
            ),
            pytest.param(
                [_declaration("controller.bin", "../controller.bin", 8)],
                "destination must be a normalized relative path",
                id="escaping-destination",
            ),
            pytest.param(
                [
                    _declaration("controller.bin", "chip/controller.bin", 8),
                    _declaration("other.bin", "chip/controller.bin", 8),
                ],
                "must not contain duplicate destinations",
                id="duplicate-destination",
            ),
            pytest.param(
                [_declaration("controller.bin", "chip/controller.bin", 0)],
                r"size must be an integer in 1\.\.4294967295",
                id="zero-size",
            ),
        ],
    )
    def test_firmware_schema_rejects_invalid_records(
        self, records: list[dict[str, object]], reason: str
    ) -> None:
        """Reject each invalid field with its own diagnostic."""
        with pytest.raises(SystemExit, match=reason):
            values.firmware_array(records, "target bluetooth firmware")

    def test_unreceipted_and_incomplete_groups_are_not_admitted(
        self, firmware_generation: FirmwareInputs
    ) -> None:
        """Only complete groups admitted by the current receipt enter a build."""
        unreceipted = firmware_generation.phone / "groups/bluetooth"
        unreceipted.mkdir(parents=True)
        (unreceipted / "controller.bin").write_bytes(b"firmware")
        assert firmware_generation.capture() == {}
        shutil.rmtree(firmware_generation.phone)
        firmware_generation.write_group("bluetooth", {"controller.bin": b"firmware"})

        captured = firmware_generation.capture()

        assert (tuple(captured)) == (("bluetooth",))
        assert (captured["bluetooth"][0].contents) == (b"firmware")
        firmware_generation.groups["audio-profile"] = [
            _declaration("profile.bin", "fplinux/profile.bin", 7),
            _declaration("second.bin", "fplinux/second.bin", 3),
        ]
        audio = firmware_generation.write_group(
            "audio-profile", {"profile.bin": b"profile", "second.bin": b"two"}
        )
        (audio / "second.bin").unlink()
        assert firmware_generation.capture() == {}

    def test_checkout_local_phone_data_is_ignored_without_automatic_migration(
        self, firmware_generation: FirmwareInputs
    ) -> None:
        """Only the persistent store supplies inputs; old checkout directories stay untouched."""
        old = firmware_generation.root / ".cache/device-data/demo/phone/groups/bluetooth"
        old.mkdir(parents=True)
        (old / "controller.bin").write_bytes(b"firmware")

        assert (firmware_generation.capture()) == ({})
        assert (old / "controller.bin").read_bytes() == b"firmware"

    def test_installer_writes_exact_bytes_with_private_mode(
        self, firmware_generation: FirmwareInputs
    ) -> None:
        """The installer writes an admitted firmware input directly with mode 0600."""
        firmware_generation.write_group("bluetooth", {"controller.bin": b"firmware"})
        rootfs_firmware = firmware_generation.capture()["bluetooth"]
        rootfs = firmware_generation.root / "rootfs"
        (rootfs / "lib").mkdir(parents=True)

        firmware_inputs.install_firmware_inputs(rootfs, rootfs_firmware)

        installed = rootfs / "lib/firmware/chip/controller.bin"
        assert (installed.read_bytes()) == (b"firmware")
        assert (installed.stat().st_mode & 0o777) == (0o600)

    @pytest.mark.parametrize(
        ("contents", "mode", "error"),
        [
            pytest.param(b"changed!", 0o600, "bytes do not match", id="changed-bytes"),
            pytest.param(b"firmware", 0o644, "mode is 0644, expected 0600", id="public-mode"),
        ],
    )
    def test_installed_firmware_verifier_rejects_changed_bytes_and_mode(
        self, firmware_generation: FirmwareInputs, contents: bytes, mode: int, error: str
    ) -> None:
        """Verification rejects either material corruption of a controlled destination."""
        firmware_generation.write_group("bluetooth", {"controller.bin": b"firmware"})
        rootfs_firmware = firmware_generation.capture()["bluetooth"]
        rootfs = firmware_generation.root / "rootfs"
        installed = rootfs / "lib/firmware/chip/controller.bin"
        installed.parent.mkdir(parents=True)
        installed.write_bytes(contents)
        installed.chmod(mode)

        with pytest.raises(SystemExit, match=error):
            firmware_inputs.verify_installed_firmware_inputs(rootfs, rootfs_firmware)

    def test_compressed_firmware_roundtrips_with_private_mode(
        self, firmware_generation: FirmwareInputs
    ) -> None:
        """The kernel XZ fallback supplies admitted bytes without a plain duplicate."""
        contents = bytes(range(256)) * 32
        firmware = firmware_inputs.FirmwareInput(
            source="controller.bin",
            destination="chip/controller.bin",
            contents=contents,
            sha256=hashlib.sha256(contents).hexdigest(),
        )
        rootfs = firmware_generation.root / "compressed-rootfs"
        rootfs.mkdir()

        firmware_inputs.install_firmware_inputs(rootfs, (firmware,))

        installed = rootfs / "lib/firmware/chip/controller.bin.xz"
        assert not (installed.with_suffix("").exists())
        assert (installed.stat().st_size) < (len(contents))
        assert (installed.stat().st_mode & 0o777) == (0o600)
        decoder = lzma.LZMADecompressor(format=lzma.FORMAT_XZ)
        assert (decoder.decompress(installed.read_bytes())) == (contents)
        assert decoder.eof
        assert (decoder.check) == (lzma.CHECK_CRC32)
        firmware_inputs.verify_installed_firmware_inputs(rootfs, (firmware,))

        installed.write_bytes(b"invalid compressed firmware")
        with pytest.raises(SystemExit, match="installed firmware cannot be verified"):
            firmware_inputs.verify_installed_firmware_inputs(rootfs, (firmware,))

    @pytest.mark.parametrize(
        "destination",
        [
            "ums9117/gsm_dsp.bin",
            "ums9117/lte_dsp.bin",
            "fplinux/inoi244-lte-calibration-downloaded.bin",
            "fplinux/inoi244-lte-calibration-protect.bin",
        ],
    )
    def test_request_firmware_direct_destinations_stay_uncompressed(
        self, firmware_generation: FirmwareInputs, destination: str
    ) -> None:
        """Modem firmware loaded with request_firmware_direct() must not ship as .xz."""
        contents = bytes(range(256)) * 32
        firmware = firmware_inputs.FirmwareInput(
            source="blob.bin",
            destination=destination,
            contents=contents,
            sha256=hashlib.sha256(contents).hexdigest(),
        )
        rootfs = firmware_generation.root / "direct-rootfs"
        rootfs.mkdir()

        firmware_inputs.install_firmware_inputs(rootfs, (firmware,))

        installed = rootfs / "lib/firmware" / destination
        assert installed.read_bytes() == contents
        assert not installed.with_name(installed.name + ".xz").exists()
        firmware_inputs.verify_installed_firmware_inputs(rootfs, (firmware,))
