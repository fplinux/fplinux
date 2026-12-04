# SPDX-License-Identifier: GPL-2.0-only
"""Behavioral checks for named device-data groups in immutable builds."""

from __future__ import annotations

import hashlib
import lzma
import shutil
from dataclasses import dataclass
from typing import TYPE_CHECKING
from unittest import mock

import pytest
from fplinux_cli.alpine import recipes as alpine_recipes
from fplinux_cli.alpine import rootfs_state as alpine_state
from fplinux_cli.artifacts.release_identity import ReleaseContext
from fplinux_cli.device_data import inputs as firmware_inputs
from fplinux_cli.device_data.formats import AudioProfileContext
from fplinux_cli.device_data.original_files import read_original_files, save_original_files
from fplinux_cli.device_data.prepare import DeviceDataSpec, DeviceDataTools, prepare_from_originals
from fplinux_cli.manifests import values
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.workspace import build_inputs as workspace_module
from fplinux_cli.workspace import staging as workspace_staging

from tests import ROOT

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.workspace.capture import WorkspaceSnapshot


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

    @pytest.mark.parametrize(
        ("target", "profile", "personal_data_is_build_input"),
        [
            pytest.param("nokia-ta1618", None, False, id="ums-ram-runtime-data"),
            pytest.param("nokia-ta1618", "microsd-uboot", True, id="ums-external-build-data"),
            pytest.param("xiaomi-qin-1s-plus", None, False, id="sc9820e-ram-runtime-data"),
            pytest.param(
                "xiaomi-qin-1s-plus", "microsd-uboot", True, id="sc9820e-external-build-data"
            ),
        ],
    )
    def test_profile_bytes_affect_only_builds_that_deliver_personal_data(
        self,
        firmware_generation: FirmwareInputs,
        target: str,
        profile: str | None,
        *,
        personal_data_is_build_input: bool,
    ) -> None:
        """Runtime capsules leave build identity fixed; rootfs delivery captures private inputs."""
        firmware_generation.write_group("bluetooth", {"controller.bin": b"firmware"})
        firmware_generation.write_group("audio-profile", {"profile.bin": b"profile"})
        target_config = load_target(target, profile)
        target_config["device_data"]["groups"] = firmware_generation.groups
        release = ReleaseContext("012345abcdef", "1.0.0", None, "012345abcdef" + "0" * 52)
        selected_data_root = firmware_generation.root / "managed"

        def snapshot(phone_data: Path) -> WorkspaceSnapshot:
            return workspace_module.target_workspace_snapshot(
                target,
                profile,
                phone_data=phone_data,
                prepared_firmware=firmware_generation.capture(root=phone_data),
                release_context=release,
                selected_data_root=selected_data_root,
            )

        with mock.patch.object(workspace_module, "load_target", return_value=target_config):
            first = snapshot(firmware_generation.phone.parent)
            unrelated_path = firmware_generation.phone / "groups/audio-profile/unrelated.bin"
            unrelated_path.write_bytes(b"ignored")
            unrelated = snapshot(firmware_generation.phone.parent)
            firmware_generation.write_group("audio-profile", {"profile.bin": b"changed"})
            changed = snapshot(firmware_generation.phone.parent)
            staged = workspace_staging.stage_workspace_snapshot(
                first, selected_data_root=selected_data_root
            )
            other_store = firmware_generation.root / "other-phone"
            shutil.copytree(firmware_generation.phone.parent, other_store)
            firmware_generation.write_group(
                "audio-profile", {"profile.bin": b"custom!"}, root=other_store
            )
            other_phone = snapshot(other_store)
            staged_other = workspace_staging.stage_workspace_snapshot(
                other_phone, selected_data_root=selected_data_root
            )

        assert (first.recipe) == (unrelated.recipe)
        assert (first.recipe != changed.recipe) is personal_data_is_build_input
        assert (changed.recipe != other_phone.recipe) is personal_data_is_build_input
        staged_profile = staged / (
            f".fplinux-inputs/device-data/{target}/groups/audio-profile/fplinux/profile.bin"
        )
        if personal_data_is_build_input:
            assert (staged_profile.read_bytes()) == (b"profile")
            assert (staged_profile.stat().st_mode & 0o777) == (0o600)
            assert (
                staged_other
                / f".fplinux-inputs/device-data/{target}/groups/audio-profile/fplinux/profile.bin"
            ).read_bytes() == b"custom!"
        else:
            assert not staged_profile.exists()

    def test_rootfs_receipt_depends_on_bluetooth_not_audio_or_adjacent_files(
        self, firmware_generation: FirmwareInputs
    ) -> None:
        """Rootfs reuse follows Bluetooth bytes, independently of the kernel-only profile."""
        bluetooth = firmware_generation.write_group("bluetooth", {"controller.bin": b"firmware"})
        firmware_generation.write_group("audio-profile", {"profile.bin": b"profile"})

        def rootfs_recipe() -> str:
            return alpine_recipes.alpine_rootfs_recipe(
                "1" * 64,
                "2" * 64,
                ("fplinux-base",),
                release=ReleaseContext("012345abcdef", "1.0.0", None, "012345abcdef" + "0" * 52),
                firmware_inputs=firmware_inputs.rootfs_firmware_inputs(
                    firmware_generation.capture()
                ),
            )

        first = rootfs_recipe()
        output = alpine_state.rootfs_output(firmware_generation.root / "state", first)
        output.mkdir(parents=True)
        (output / alpine_state.ROOTFS_NAME).write_bytes(b"rootfs")
        (output / "initramfs.cpio").write_bytes(b"boot archive")
        alpine_state.write_receipt(output, first)
        assert alpine_state.receipt_matches(output, first)

        (bluetooth / "unrelated.bin").write_bytes(b"ignored")
        adjacent_changed = rootfs_recipe()
        assert (adjacent_changed) == (first)
        assert alpine_state.receipt_matches(output, adjacent_changed)

        firmware_generation.write_group("audio-profile", {"profile.bin": b"changed"})
        audio_changed = rootfs_recipe()
        assert (audio_changed) == (first)
        assert alpine_state.receipt_matches(output, audio_changed)

        firmware_generation.write_group("bluetooth", {"controller.bin": b"changed!"})
        bluetooth_changed = rootfs_recipe()
        assert (bluetooth_changed) != (first)
        assert not (alpine_state.receipt_matches(output, bluetooth_changed))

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

    def test_radio_image_and_calibration_reach_the_rootfs_and_change_its_receipt(
        self, firmware_generation: FirmwareInputs
    ) -> None:
        """Both radio inputs are available to the firmware loader and invalidate rootfs reuse."""
        firmware_generation.groups["wcn-firmware"] = [
            _declaration("radio.bin", "chip/radio.bin", 5),
            _declaration("calibration.bin", "chip/calibration.bin", 4),
        ]
        firmware_generation.write_group(
            "wcn-firmware", {"radio.bin": b"image", "calibration.bin": b"cali"}
        )
        captured = firmware_inputs.rootfs_firmware_inputs(firmware_generation.capture())
        first = alpine_recipes.alpine_rootfs_recipe(
            "1" * 64,
            "2" * 64,
            ("fplinux-base",),
            release=ReleaseContext("012345abcdef", "1.0.0", None, "012345abcdef" + "0" * 52),
            firmware_inputs=captured,
        )
        rootfs = firmware_generation.root / "radio-rootfs"
        rootfs.mkdir()

        firmware_inputs.install_firmware_inputs(rootfs, captured)

        assert (rootfs / "lib/firmware/chip/radio.bin").read_bytes() == b"image"
        assert (rootfs / "lib/firmware/chip/calibration.bin").read_bytes() == b"cali"
        firmware_generation.write_group(
            "wcn-firmware", {"radio.bin": b"image", "calibration.bin": b"new!"}
        )
        changed = alpine_recipes.alpine_rootfs_recipe(
            "1" * 64,
            "2" * 64,
            ("fplinux-base",),
            release=ReleaseContext("012345abcdef", "1.0.0", None, "012345abcdef" + "0" * 52),
            firmware_inputs=firmware_inputs.rootfs_firmware_inputs(firmware_generation.capture()),
        )
        assert changed != first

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
