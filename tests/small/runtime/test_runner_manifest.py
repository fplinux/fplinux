# SPDX-License-Identifier: GPL-2.0-only
"""Runtime-manifest format tests through the shipped RAM runner consumer."""

from __future__ import annotations

import json
import sys
from pathlib import Path
from typing import Any
from unittest import mock

import pytest
from fplinux_cli.runtime import bundle as bundle_runtime
from fplinux_cli.runtime.phone_data import _phone_data_tools

from tests import ROOT
from tests.fixtures.runtime_manifest import runtime_manifest

RUNNER = bundle_runtime


class BundleReadErrorTests:
    """Report an unreadable payload before any adapter is loaded."""

    def test_unreadable_payload_reports_the_path_without_exposing_an_os_exception(self) -> None:
        """Filesystem access denial is a normal command failure, including when run as root."""
        path = Path("image/ramboot.bin")
        # Replace only the OS read boundary; permission bits are ineffective under root.
        with (
            mock.patch.object(
                Path, "open", side_effect=PermissionError(13, "Permission denied", path)
            ),
            pytest.raises(SystemExit, match=r"fplinux run: .*Permission denied.*ramboot.bin"),
        ):
            RUNNER.digest(path)


class PythonRuntimeTests:
    """Admit the two Python series used by the checkout and standalone runners."""

    @pytest.mark.parametrize("minor", [14, 15], ids=["python-3.14", "python-3.15"])
    def test_accepts_checkout_and_archive_python(self, minor: int) -> None:
        """Admit each interpreter the runtime currently uses."""
        with mock.patch.object(sys, "version_info", mock.Mock(major=3, minor=minor)):
            RUNNER.host_preflight()

    @pytest.mark.parametrize(
        ("major", "minor"),
        [pytest.param(3, 13, id="python-3.13"), pytest.param(3, 16, id="python-3.16")],
    )
    def test_rejects_other_python_series(self, major: int, minor: int) -> None:
        """Older and unsupported newer interpreters fail before phone access."""
        with (
            mock.patch.object(
                sys,
                "version_info",
                mock.Mock(major=major, minor=minor),
            ),
            pytest.raises(
                SystemExit, match=rf"Python 3\.14 or 3\.15 is required \(found {major}\.{minor}\)"
            ),
        ):
            RUNNER.host_preflight()


@pytest.fixture
def runtime_manifest_path(tmp_path: Path) -> Path:
    """Create one isolated runtime-manifest path."""
    return tmp_path / "runtime-manifest.json"


def load_manifest(runtime_manifest_path: Path, manifest: dict[str, Any]) -> dict[str, Any]:
    """Load one manifest through the shipped consumer."""
    runtime_manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
    runtime = RUNNER.load_runtime_manifest(runtime_manifest_path)
    return RUNNER.validate_runtime_identity(runtime)


@pytest.fixture
def parallel_nand() -> dict[str, Any]:
    """Declare the reader and complete geometry of a parallel NAND runtime."""
    return {
        "raw_device": "/dev/ums9117-nand-raw",
        "interface": "parallel",
        "id": 0xBA98,
        "raw_page_bytes": 1088,
        "page_main_bytes": 1024,
        "oob_bytes": 64,
        "pages_per_block": 64,
        "block_count": 2048,
        "ecc_format": "ums9117-bch12",
        "acquisition_recipe": "a" * 64,
    }


def test_admits_parallel_nand_runtime(
    runtime_manifest_path: Path, parallel_nand: dict[str, Any]
) -> None:
    """The runner retains the declared interface and layout for backup and preparation."""
    manifest = runtime_manifest()
    manifest["nand"] = parallel_nand

    assert load_manifest(runtime_manifest_path, manifest)["nand"] == parallel_nand


@pytest.mark.parametrize(
    ("changed_fields", "message"),
    [
        pytest.param({"interface": "mmc"}, "interface must be spi or parallel", id="interface"),
        pytest.param({"interface": "spi"}, "SPI geometry is selected by the reader", id="spi"),
        pytest.param(
            {"block_count": True}, "block_count must be an integer", id="boolean-block-count"
        ),
        pytest.param(
            {"oob_bytes": 128}, "raw_page_bytes must equal page_main_bytes", id="page-total"
        ),
        pytest.param({"ecc_format": []}, "ecc_format must be a non-empty string", id="ecc-type"),
        pytest.param({"ecc_format": ""}, "ecc_format must be a non-empty string", id="ecc-empty"),
    ],
)
def test_rejects_inconsistent_runtime_nand_declaration(
    runtime_manifest_path: Path,
    parallel_nand: dict[str, Any],
    changed_fields: dict[str, object],
    message: str,
) -> None:
    manifest = runtime_manifest()
    manifest["nand"] = {**parallel_nand, **changed_fields}

    with pytest.raises(SystemExit, match=message):
        load_manifest(runtime_manifest_path, manifest)


@pytest.mark.parametrize(
    ("changed_fields", "message"),
    [
        (
            {"page_main_bytes": 960, "oob_bytes": 128},
            "page_main_bytes disagrees with its ums9117-bch12 format",
        ),
        ({"ecc_format": "other"}, "ECC requires ums9117-bch12"),
        (
            {"raw_page_bytes": 2112, "page_main_bytes": 2048, "oob_bytes": 64},
            "1088- or 2176-byte UMS9117 pages",
        ),
    ],
)
def test_selected_adapter_rejects_unsupported_nand_ecc(
    runtime_manifest_path: Path,
    parallel_nand: dict[str, Any],
    changed_fields: dict[str, object],
    message: str,
) -> None:
    manifest = runtime_manifest()
    manifest["nand"] = {**parallel_nand, **changed_fields}
    runtime = load_manifest(runtime_manifest_path, manifest)

    with pytest.raises(SystemExit, match=message):
        RUNNER.validate_admitted_adapter(ROOT, runtime)


@pytest.mark.parametrize("missing", ["module", "tool"])
def test_runtime_rejects_nand_preparation_without_its_selected_corrector(
    runtime_manifest_path: Path, parallel_nand: dict[str, Any], missing: str
) -> None:
    manifest = runtime_manifest()
    manifest["nand"] = parallel_nand
    module = "platforms/ums9117/host/nand_ecc.py"
    manifest["device_data"] = {
        "parser": None,
        "originals_parser": None,
        "ecc_module": module if missing != "module" else None,
        "groups": {"audio": [{"source": "audio.bin", "destination": "audio.bin"}]},
        "required_groups": ["audio"],
        "audio_policy": {
            "speaker_vibration": False,
            "speaker_from_headphones": False,
            "headfree_headphones_only": False,
            "outputs": [],
        },
        "preparation_recipe": "b" * 64,
        "fitted": False,
        "marlin2_features": None,
    }
    manifest["sha256"][module] = "c" * 64
    if missing != "tool":
        manifest["host_tools"]["nand_ecc"] = "host/corrector"
        manifest["sha256"]["host/corrector"] = "d" * 64

    with pytest.raises(SystemExit, match="requires its declared ECC module and host tool"):
        load_manifest(runtime_manifest_path, manifest)


def test_runtime_rejects_ums_audio_without_outputs(
    runtime_manifest_path: Path, parallel_nand: dict[str, Any]
) -> None:
    manifest = runtime_manifest()
    manifest["nand"] = parallel_nand
    manifest["device_data"] = {
        "parser": None,
        "originals_parser": None,
        "ecc_module": None,
        "groups": {"audio-profile": [{"source": "audio.bin", "destination": "audio.bin"}]},
        "required_groups": ["audio-profile"],
        "audio_policy": {
            "speaker_vibration": False,
            "speaker_from_headphones": False,
            "headfree_headphones_only": False,
            "outputs": [],
        },
        "preparation_recipe": "b" * 64,
        "fitted": False,
        "marlin2_features": None,
    }

    with pytest.raises(SystemExit, match="UMS9117 audio-profile requires declared outputs"):
        load_manifest(runtime_manifest_path, manifest)


def test_runtime_preparation_uses_the_declared_corrector_path(tmp_path: Path) -> None:
    admitted = RUNNER.ValidatedBundle(
        root=tmp_path,
        runtime={"host_tools": {"nand_ecc": "host/selected-corrector.exe"}, "emmc": None},
        generation="a" * 64,
        device_identity="b" * 64,
        windows=None,
    )

    assert _phone_data_tools(admitted).nand_ecc == tmp_path / "host/selected-corrector.exe"


def test_rejects_runtime_parallel_reader_without_its_full_layout(
    runtime_manifest_path: Path, parallel_nand: dict[str, Any]
) -> None:
    manifest = runtime_manifest()
    del parallel_nand["pages_per_block"]
    manifest["nand"] = parallel_nand

    with pytest.raises(SystemExit, match="parallel interface requires a complete NAND layout"):
        load_manifest(runtime_manifest_path, manifest)


@pytest.fixture
def emmc_manifest() -> dict[str, Any]:
    """Declare optional radio data alongside mandatory audio for one MMC reader."""
    manifest = runtime_manifest()
    manifest["identity"]["platform"] = {
        "name": "sc9820e",
        "vendor": "Unisoc",
        "soc": "SC9820E",
        "aliases": [],
        "compatible": "sprd,sc9820e",
        "display_name": "Unisoc SC9820E",
    }
    manifest["adapter_dependencies"] = ["scripts/fplinux_cli/fdt.py"]
    manifest["emmc"] = {
        "raw_device": "/dev/mmcblk1",
        "files": [
            {"name": "audio_para", "locations": [["system", "/etc/audio_para"]], "max_bytes": 100}
        ],
        "acquisition_recipe": "a" * 64,
    }
    manifest["device_data"] = {
        "parser": None,
        "originals_parser": "targets/demo/phone_data.py",
        "ecc_module": None,
        "groups": {
            "audio-profile": [{"source": "audio.bin", "destination": "audio.bin"}],
            "wcn-firmware": [{"source": "wcn.bin", "destination": "wcn.bin"}],
        },
        "required_groups": ["audio-profile"],
        "audio_policy": {
            "speaker_vibration": False,
            "speaker_from_headphones": False,
            "headfree_headphones_only": False,
            "outputs": [],
        },
        "preparation_recipe": "b" * 64,
        "fitted": False,
        "marlin2_features": None,
    }
    for relative in (
        "platforms/sc9820e/host/adapter.py",
        "targets/demo/phone_data.py",
        "scripts/fplinux_cli/fdt.py",
        "scripts/fplinux_cli/device_data/emmc.py",
        "scripts/fplinux_cli/runtime/emmc_files.py",
        "scripts/fplinux_cli/runtime/emmc-files/collect.sh",
    ):
        manifest["sha256"][relative] = "c" * 64
    return manifest


def test_fm_policy_cannot_claim_marlin_radio_without_wcn_firmware(
    runtime_manifest_path: Path, emmc_manifest: dict[str, Any]
) -> None:
    emmc_manifest["device_data"]["marlin2_features"] = 4
    del emmc_manifest["device_data"]["groups"]["wcn-firmware"]
    with pytest.raises(SystemExit, match="marlin2_features requires a valid radio mask"):
        load_manifest(runtime_manifest_path, emmc_manifest)


def test_sc9820e_runtime_requires_a_hash_for_its_fdt_parser(
    runtime_manifest_path: Path, emmc_manifest: dict[str, Any]
) -> None:
    del emmc_manifest["sha256"]["scripts/fplinux_cli/fdt.py"]
    with pytest.raises(SystemExit, match="runtime hashes do not include"):
        load_manifest(runtime_manifest_path, emmc_manifest)


@pytest.mark.parametrize("required", [[], ["audio-profile"]])
def test_emmc_manifest_retains_optional_groups_without_requiring_them(
    runtime_manifest_path: Path, emmc_manifest: dict[str, Any], required: list[str]
) -> None:
    emmc_manifest["device_data"]["required_groups"] = required
    loaded = load_manifest(runtime_manifest_path, emmc_manifest)
    assert loaded["emmc"]["raw_device"] == "/dev/mmcblk1"
    assert loaded["device_data"]["required_groups"] == required
    assert "wcn-firmware" in loaded["device_data"]["groups"]


@pytest.mark.parametrize("required", [["unknown"], ["audio-profile", "audio-profile"], [1]])
def test_emmc_manifest_rejects_invalid_required_groups(
    runtime_manifest_path: Path, emmc_manifest: dict[str, Any], required: object
) -> None:
    emmc_manifest["device_data"]["required_groups"] = required
    with pytest.raises(SystemExit, match="required_groups must name unique declared groups"):
        load_manifest(runtime_manifest_path, emmc_manifest)


@pytest.mark.parametrize(
    "device", ["/dev/mmcblk1p1", "/dev/nand-raw", "/dev/mmcblk", "/outside/mmcblk1"]
)
def test_emmc_manifest_rejects_nonwhole_mmc_sources(
    runtime_manifest_path: Path, emmc_manifest: dict[str, Any], device: str
) -> None:
    emmc_manifest["emmc"]["raw_device"] = device
    with pytest.raises(SystemExit, match="whole /dev/mmcblkN"):
        load_manifest(runtime_manifest_path, emmc_manifest)


@pytest.mark.parametrize(
    "missing",
    [
        "targets/demo/phone_data.py",
        "scripts/fplinux_cli/runtime/emmc-files/collect.sh",
        "scripts/fplinux_cli/device_data/emmc.py",
    ],
)
def test_emmc_manifest_rejects_an_incomplete_preparation_closure(
    runtime_manifest_path: Path, emmc_manifest: dict[str, Any], missing: str
) -> None:
    del emmc_manifest["sha256"][missing]
    with pytest.raises(SystemExit, match="required runtime closure"):
        load_manifest(runtime_manifest_path, emmc_manifest)


def test_emmc_manifest_uses_the_shared_original_location_admission(
    runtime_manifest_path: Path, emmc_manifest: dict[str, Any]
) -> None:
    emmc_manifest["emmc"]["files"][0]["locations"] = [["system", "/etc/../private"]]
    runtime = load_manifest(runtime_manifest_path, emmc_manifest)
    with pytest.raises(SystemExit, match="unsafe source location"):
        RUNNER.validate_admitted_adapter(ROOT, runtime)


def test_emmc_manifest_rejects_a_reader_for_another_platform(
    runtime_manifest_path: Path, emmc_manifest: dict[str, Any]
) -> None:
    emmc_manifest["identity"]["platform"]["name"] = "ums9117"
    emmc_manifest["device_data"] = None
    emmc_manifest["adapter_dependencies"] = []
    runtime = load_manifest(runtime_manifest_path, emmc_manifest)
    with pytest.raises(SystemExit, match="does not support the runtime eMMC reader"):
        RUNNER.validate_admitted_adapter(ROOT, runtime)


class RuntimeManifestTests:
    """The bundled runner accepts only its exact manifest contract."""

    @pytest.mark.parametrize("recipe", [None, "", "a" * 63, "A" * 64, "g" * 64])
    def test_rejects_nand_without_a_content_derived_acquisition_recipe(
        self, runtime_manifest_path: Path, recipe: object
    ) -> None:
        """A runner cannot reuse a raw backup using an absent or malformed identity."""
        manifest = runtime_manifest()
        manifest["nand"] = {"raw_device": "/dev/raw-nand", "acquisition_recipe": recipe}
        with pytest.raises(SystemExit, match="acquisition_recipe must be"):
            load_manifest(runtime_manifest_path, manifest)

    def test_accepts_nand_identity_without_preparation_groups(
        self, runtime_manifest_path: Path
    ) -> None:
        """Raw backup support does not require a derived phone-data parser."""
        manifest = runtime_manifest()
        manifest["nand"] = {"raw_device": "/dev/raw-nand", "acquisition_recipe": "a" * 64}
        loaded = load_manifest(runtime_manifest_path, manifest)
        assert loaded["nand"]["acquisition_recipe"] == "a" * 64
        assert loaded["device_data"] is None

    def test_accepts_the_exact_runtime_contract(self, runtime_manifest_path: Path) -> None:
        """Accept a complete manifest with the Linux USB device identity and timeout."""
        loaded = load_manifest(runtime_manifest_path, runtime_manifest())

        assert (loaded["personalization"]["bytes"]) == (512)
        assert loaded["usb"]["linux_gadget"] == {
            "vendor_id": 0x0525,
            "product_id": 0xA4A7,
            "wait_seconds": 30,
        }
        assert (loaded["identity"]["target"]["display_name"]) == ("Demo Phone (D-1, D-2)")
        assert loaded["release_id"] == "aaaaaaaaaaaa"
        assert loaded["source_commit"] == "a" * 40
        assert loaded["source_snapshot"] == "b" * 64

    def test_accepts_a_source_archive_without_a_git_commit(
        self, runtime_manifest_path: Path
    ) -> None:
        """A source snapshot remains explicit when its archive has no Git checkout."""
        manifest = runtime_manifest()
        manifest["release_id"] = "bbbbbbbbbbbb"
        manifest["source_commit"] = None

        loaded = load_manifest(runtime_manifest_path, manifest)

        assert loaded["source_commit"] is None

    @pytest.mark.parametrize("field", ["release_id", "source_commit", "source_snapshot"])
    def test_rejects_a_runtime_without_its_complete_release_identity(
        self, runtime_manifest_path: Path, field: str
    ) -> None:
        """Every release field is mandatory, including a nullable source commit."""
        manifest = runtime_manifest()
        del manifest[field]

        with pytest.raises(SystemExit, match="runtime manifest must contain exactly"):
            load_manifest(runtime_manifest_path, manifest)

    @pytest.mark.parametrize("field", ["release_id", "source_commit", "source_snapshot"])
    @pytest.mark.parametrize("value", ["", 1])
    def test_rejects_an_empty_or_nonstring_release_identity(
        self, runtime_manifest_path: Path, field: str, value: object
    ) -> None:
        """Present release fields cannot replace their source identity with empty data."""
        manifest = runtime_manifest()
        manifest[field] = value

        with pytest.raises(SystemExit, match="must be a non-empty string"):
            load_manifest(runtime_manifest_path, manifest)

    @pytest.mark.parametrize(
        ("build_type", "accepted"),
        [
            pytest.param("release", True, id="release"),
            pytest.param("debug", True, id="debug"),
            pytest.param(None, False, id="missing"),
            pytest.param("other", False, id="unknown"),
        ],
    )
    def test_build_type_is_explicit_and_has_no_missing_or_unknown_fallback(
        self, runtime_manifest_path: Path, build_type: str | None, *, accepted: bool
    ) -> None:
        """A standalone runner cannot reinterpret a bundle's kernel capabilities."""
        manifest = runtime_manifest()
        if build_type is None:
            del manifest["build_type"]
        else:
            manifest["build_type"] = build_type
        if accepted:
            assert (load_manifest(runtime_manifest_path, manifest)["build_type"]) == (build_type)
        else:
            with pytest.raises(SystemExit):
                load_manifest(runtime_manifest_path, manifest)

    def test_manifest_validation_does_not_execute_identity_code(
        self, runtime_manifest_path: Path
    ) -> None:
        """Manifest validation returns identity data without importing its implementation."""
        runtime_manifest_path.write_text(json.dumps(runtime_manifest()), encoding="utf-8")
        with mock.patch.object(
            RUNNER,
            "identity_module",
            side_effect=AssertionError("identity helper executed too early"),
        ):
            loaded = RUNNER.load_runtime_manifest(runtime_manifest_path)

        assert isinstance(loaded["identity"], dict)

    def test_rejects_a_handoff_without_authenticated_usb_transport(
        self, runtime_manifest_path: Path
    ) -> None:
        """Every delivered phone runtime requires its authenticated USB connection."""
        manifest = runtime_manifest()
        manifest["transport"] = "none"

        with pytest.raises(SystemExit, match="runtime transport"):
            load_manifest(runtime_manifest_path, manifest)

    def test_accepts_identity_without_unverified_codes_or_aliases(
        self, runtime_manifest_path: Path
    ) -> None:
        """An empty token array remains an explicit statement that no code is known."""
        manifest = runtime_manifest()
        manifest["identity"]["target"]["hardware_codes"] = []
        manifest["identity"]["target"]["display_name"] = "Demo Phone"
        manifest["identity"]["platform"]["aliases"] = []

        loaded = load_manifest(runtime_manifest_path, manifest)

        assert (loaded["identity"]["target"]["hardware_codes"]) == ([])
        assert (loaded["identity"]["platform"]["aliases"]) == ([])

    def test_rejects_one_compatible_for_both_target_and_platform(
        self, runtime_manifest_path: Path
    ) -> None:
        """Require an exact machine identity followed by a distinct SoC fallback."""
        manifest = runtime_manifest()
        manifest["identity"]["platform"]["compatible"] = "demo,phone"

        with pytest.raises(SystemExit, match="compatibles must differ"):
            load_manifest(runtime_manifest_path, manifest)

    def test_rejects_an_unknown_host_transport(self, runtime_manifest_path: Path) -> None:
        """Transport selection remains a closed runtime contract."""
        manifest = runtime_manifest()
        manifest["transport"] = "serial"

        with pytest.raises(SystemExit, match="runtime transport must be usb-ncm"):
            load_manifest(runtime_manifest_path, manifest)

    @pytest.mark.parametrize(
        "missing_key", ["profile", "transport"], ids=["missing-profile", "missing-transport"]
    )
    def test_rejects_a_runtime_manifest_missing_required_fields(
        self, runtime_manifest_path: Path, missing_key: str
    ) -> None:
        """Omitted profile and transport fields are rejected rather than defaulted."""
        manifest = runtime_manifest()
        del manifest[missing_key]

        with pytest.raises(SystemExit, match="runtime manifest must contain exactly"):
            load_manifest(runtime_manifest_path, manifest)

    def test_rejects_an_unknown_runtime_field(self, runtime_manifest_path: Path) -> None:
        """Reject fields outside the exact runtime contract."""
        manifest = runtime_manifest()
        manifest["unexpected"] = "value"

        with pytest.raises(SystemExit, match="runtime manifest must contain exactly"):
            load_manifest(runtime_manifest_path, manifest)

    @pytest.mark.parametrize(
        "brand",
        [
            pytest.param(" Demo", id="leading-space"),
            pytest.param("Demo  Devices", id="double-space"),
            pytest.param("Démo", id="non-ascii"),
            pytest.param("Demo\nDevices", id="newline"),
        ],
    )
    def test_rejects_noncanonical_identity_text(
        self, runtime_manifest_path: Path, brand: str
    ) -> None:
        """Identity text is stable printable ASCII without padding or doubled spaces."""
        manifest = runtime_manifest()
        manifest["identity"]["target"]["brand"] = brand
        with (
            pytest.raises(SystemExit, match="canonical printable ASCII text"),
        ):
            load_manifest(runtime_manifest_path, manifest)

    def test_rejects_identity_that_does_not_derive_its_display_name(
        self, runtime_manifest_path: Path
    ) -> None:
        """Display names cannot become a second independently editable identity."""
        manifest = runtime_manifest()
        manifest["identity"]["target"]["display_name"] = "Independent label"

        with pytest.raises(SystemExit, match="display_name must be derived"):
            load_manifest(runtime_manifest_path, manifest)

        manifest = runtime_manifest()
        manifest["identity"]["platform"]["display_name"] = "Independent platform"

        with pytest.raises(SystemExit, match="display_name must be derived"):
            load_manifest(runtime_manifest_path, manifest)

    @pytest.mark.parametrize(
        "hardware_codes",
        [
            pytest.param("D-1", id="scalar"),
            pytest.param(["lowercase"], id="lowercase"),
            pytest.param(["D-1", "D-1"], id="duplicate"),
        ],
    )
    def test_rejects_invalid_or_duplicate_hardware_tokens(
        self, runtime_manifest_path: Path, hardware_codes: object
    ) -> None:
        """Hardware codes and aliases remain ordered arrays of unique tokens."""
        manifest = runtime_manifest()
        manifest["identity"]["target"]["hardware_codes"] = hardware_codes
        with pytest.raises(SystemExit):
            load_manifest(runtime_manifest_path, manifest)

    def test_rejects_alias_equal_to_the_platform_soc(self, runtime_manifest_path: Path) -> None:
        """An alias must add identity instead of repeating the canonical SoC name."""
        manifest = runtime_manifest()
        manifest["identity"]["platform"]["aliases"] = ["UMS9117"]

        with pytest.raises(SystemExit, match="aliases must not repeat the SoC name"):
            load_manifest(runtime_manifest_path, manifest)

    def test_rejects_noncanonical_compatible(self, runtime_manifest_path: Path) -> None:
        """Runtime identity uses one lowercase vendor,device compatible."""
        manifest = runtime_manifest()
        manifest["identity"]["target"]["compatible"] = "Nokia,TA-1618"

        with pytest.raises(SystemExit, match="lowercase vendor,device compatible"):
            load_manifest(runtime_manifest_path, manifest)

    def test_rejects_runtime_with_an_obsolete_keyboard_interface(
        self, runtime_manifest_path: Path
    ) -> None:
        """The network-only runtime declares device identity rather than a keyboard interface."""
        manifest = runtime_manifest()
        manifest["usb"]["linux_gadget"]["keyboard_interface"] = 1

        with pytest.raises(SystemExit, match="linux_gadget USB must contain exactly"):
            load_manifest(runtime_manifest_path, manifest)

    @pytest.mark.parametrize(
        "helper",
        [
            pytest.param("scripts/fplinux_cli/runtime/ssh/transport.py", id="ssh-transport"),
            pytest.param("scripts/fplinux_cli/manifests/identity.py", id="identity"),
        ],
    )
    def test_rejects_a_runtime_without_a_mandatory_runner_helper_hash(
        self, runtime_manifest_path: Path, helper: str
    ) -> None:
        """Bind both the SSH and identity consumers into the runtime closure."""
        manifest = runtime_manifest()
        del manifest["sha256"][helper]

        with (
            pytest.raises(SystemExit, match="runtime hashes do not include"),
        ):
            load_manifest(runtime_manifest_path, manifest)
